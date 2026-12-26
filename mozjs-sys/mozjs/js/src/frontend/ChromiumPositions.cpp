/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "frontend/ChromiumPositions.h"

#include <cmath>
#include <iterator>
#include <string.h>

#include "frontend/FrontendContext.h"
#include "frontend/ParseNode.h"
#include "frontend/SharedContext.h"
#include "js/friend/StackLimits.h"  // js::AutoCheckRecursionLimit
#include "util/Unicode.h"
#include "vm/Scope.h"  // js::GetScopeDataTrailingNames

using namespace js;
using namespace js::frontend;

using Kind = ParseNodeKind;

// -----------------------------------------------------------------------------
// Nodes.

static bool IsLineTerminator(char32_t ch) {
  return ch == '\n' || ch == '\r' || ch == unicode::LINE_SEPARATOR ||
         ch == unicode::PARA_SEPARATOR;
}

uint32_t ChromiumNodePositions::skipTrivia(uint32_t offset) const {
  while (true) {
    uint32_t next;
    const char32_t ch = text_.at(offset, &next);
    if (ch && unicode::IsSpace(ch)) {
      offset = next;
      continue;
    }
    if (ch != '/') {
      return offset;
    }
    const char32_t second = text_.at(next);
    if (second == '/') {
      uint32_t after;
      offset = next + 1;
      for (char32_t c = text_.at(offset, &after); c && !IsLineTerminator(c);
           c = text_.at(offset, &after)) {
        offset = after;
      }
    } else if (second == '*') {
      uint32_t after;
      offset = next + 1;
      for (char32_t c = text_.at(offset, &after); c;
           c = text_.at(offset, &after)) {
        offset = after;
        if (c == '*' && text_.at(offset) == '/') {
          offset++;
          break;
        }
      }
    } else {
      return offset;
    }
  }
}

bool ChromiumNodePositions::isFoldedKey(uint32_t offset) const {
  const char32_t ch = text_.at(offset);
  return ch != '\\' && !unicode::IsIdentifierStart(ch);
}

uint32_t ChromiumNodePositions::tokenAfter(const ParseNode* node,
                                           uint32_t* parentheses) const {
  uint32_t offset = skipTrivia(node->pn_pos.end);
  if (node->isKind(Kind::DotExpr) &&
      isFoldedKey(node->as<BinaryNode>().right()->pn_pos.begin)) {
    // The node ends with the key.
    while (text_.at(offset) == ')') {
      offset = skipTrivia(offset + 1);
    }
    if (text_.at(offset) == ']') {
      offset = skipTrivia(offset + 1);
    }
  }
  uint32_t count = 0;
  while (text_.at(offset) == ')') {
    offset = skipTrivia(offset + 1);
    count++;
  }
  if (parentheses) {
    *parentheses = count;
  }
  return offset;
}

/* static */
uint32_t ChromiumNodePositions::begin(const ParseNode* node) {
  return node->isKind(Kind::Function)
             ? node->as<FunctionNode>().funbox()->extent().toStringStart
             : node->pn_pos.begin;
}

uint32_t ChromiumNodePositions::start(const ParseNode* node) const {
  uint32_t offset;
  switch (node->getKind()) {
    case Kind::DotExpr:
    case Kind::ArgumentsLength:
    case Kind::ElemExpr:
    case Kind::PrivateMemberExpr:
    case Kind::OptionalDotExpr:
    case Kind::OptionalElemExpr:
    case Kind::OptionalPrivateMemberExpr:
    case Kind::CallExpr:
    case Kind::OptionalCallExpr:
    case Kind::TaggedTemplateExpr:
      offset = start(node->as<BinaryNode>().left());
      break;
    case Kind::OptionalChain:
    case Kind::PostIncrementExpr:
    case Kind::PostDecrementExpr:
      offset = start(node->as<UnaryNode>().kid());
      break;
    case Kind::ConditionalExpr:
      offset = start(node->as<TernaryNode>().kid1());
      break;
    default:
      if (node->is<AssignmentNode>()) {
        offset = start(node->as<AssignmentNode>().left());
      } else if (node->is<ListNode>() && node->isKind(Kind::CommaExpr)) {
        offset = start(node->as<ListNode>().head());
      } else if (node->is<ListNode>() &&
                 node->getKind() >= ParseNodeKind::BinOpFirst &&
                 node->getKind() <= ParseNodeKind::BinOpLast) {
        offset = start(node->as<ListNode>().head());
      } else {
        offset = begin(node);
      }
      break;
  }
  if (node->isInParens()) {
    uint32_t count;
    tokenAfter(node, &count);
    while (count && offset) {
      offset--;
      const char32_t ch = text_.at(offset);
      if (ch == '(') {
        count--;
      } else if (ch && !unicode::IsSpace(ch)) {
        break;
      }
    }
  }
  return offset;
}

/* static */
uint32_t ChromiumNodePositions::lastToken(const ParseNode* node) {
  return node->isKind(Kind::Name) ? node->pn_pos.begin : node->pn_pos.end - 1;
}

uint32_t ChromiumNodePositions::ofInitializer(
    const ParseNode* declarator) const {
  return skipTrivia(tokenAfter(declarator->as<AssignmentNode>().left()) + 1);
}

uint32_t ChromiumNodePositions::ofLoopHead(const ParseNode* loop) const {
  const uint32_t open = skipTrivia(loop->pn_pos.begin + strlen("for"));
  return skipTrivia(open + 1);
}

// Whether the name after a dot is a keyword, whose token is not one that V8
// expects before the parenthesis of a call.
static bool IsUncallableKeyword(const ParseNode* key) {
  const TaggedParserAtomIndex atom = key->as<NameNode>().atom();
#define KEYWORD(name)                                    \
  if (atom == TaggedParserAtomIndex::WellKnown::name()) { \
    return true;                                         \
  }
  KEYWORD(break_)
  KEYWORD(case_)
  KEYWORD(catch_)
  KEYWORD(class_)
  KEYWORD(const_)
  KEYWORD(continue_)
  KEYWORD(debugger)
  KEYWORD(default_)
  KEYWORD(delete_)
  KEYWORD(do_)
  KEYWORD(else_)
  KEYWORD(enum_)
  KEYWORD(export_)
  KEYWORD(extends)
  KEYWORD(false_)
  KEYWORD(finally_)
  KEYWORD(for_)
  KEYWORD(function)
  KEYWORD(if_)
  KEYWORD(import)
  KEYWORD(in)
  KEYWORD(instanceof)
  KEYWORD(new_)
  KEYWORD(null)
  KEYWORD(return_)
  KEYWORD(switch_)
  KEYWORD(this_)
  KEYWORD(throw_)
  KEYWORD(true_)
  KEYWORD(try_)
  KEYWORD(typeof_)
  KEYWORD(var)
  KEYWORD(void_)
  KEYWORD(while_)
  KEYWORD(with)
#undef KEYWORD
  return false;
}

// Whether |object| is a call, or a member of what a call returned: V8 parses
// the rest of such a chain in a function that takes positions differently.
bool ChromiumNodePositions::continuesCall(const ParseNode* object) {
  while (!object->isInParens()) {
    switch (object->getKind()) {
      case Kind::CallExpr:
      case Kind::OptionalCallExpr:
      case Kind::SuperCallExpr:
      case Kind::SetThis:
      case Kind::OptionalDotExpr:
      case Kind::OptionalElemExpr:
      case Kind::OptionalPrivateMemberExpr:
        return true;
      case Kind::DotExpr:
      case Kind::ArgumentsLength:
      case Kind::ElemExpr:
      case Kind::PrivateMemberExpr:
      case Kind::TaggedTemplateExpr:
        object = object->as<BinaryNode>().left();
        break;
      default:
        return false;
    }
  }
  return false;
}

uint32_t ChromiumNodePositions::of(const ParseNode* node) const {
  switch (node->getKind()) {
    case Kind::OptionalChain:
      return ChromiumPositions::ScriptStart;

    case Kind::DotExpr:
    case Kind::ArgumentsLength: {
      const BinaryNode& access = node->as<BinaryNode>();
      const uint32_t key = access.right()->pn_pos.begin;
      return isFoldedKey(key) || continuesCall(access.left())
                 ? tokenAfter(access.left())
                 : key;
    }
    case Kind::PrivateMemberExpr: {
      const BinaryNode& access = node->as<BinaryNode>();
      return continuesCall(access.left()) ? tokenAfter(access.left())
                                          : access.right()->pn_pos.begin;
    }
    case Kind::OptionalDotExpr:
    case Kind::OptionalPrivateMemberExpr:
      return tokenAfter(node->as<BinaryNode>().left());

    case Kind::ElemExpr:
    case Kind::OptionalElemExpr: {
      uint32_t bracket = tokenAfter(node->as<BinaryNode>().left());
      if (text_.at(bracket) == '?') {
        bracket = skipTrivia(bracket + 2);
      }
      return bracket;
    }

    case Kind::CallExpr:
    case Kind::SuperCallExpr: {
      // The name that was called, or else the parenthesis.
      const CallNode& call = node->as<CallNode>();
      const ParseNode* callee = call.left();
      if (!callee->isInParens()) {
        switch (callee->getKind()) {
          case Kind::Name:
          case Kind::SuperBase:
            return callee->pn_pos.begin;
          case Kind::DotExpr:
          case Kind::OptionalDotExpr:
          case Kind::ArgumentsLength: {
            const ParseNode* key = callee->as<BinaryNode>().right();
            if (!isFoldedKey(key->pn_pos.begin) && !IsUncallableKeyword(key)) {
              return key->pn_pos.begin;
            }
            break;
          }
          case Kind::NewTargetExpr:
            return callee->pn_pos.end - strlen("target");
          case Kind::ImportMetaExpr:
            return callee->pn_pos.end - strlen("meta");
          default:
            break;
        }
      }
      return call.right()->pn_pos.begin;
    }
    case Kind::OptionalCallExpr:
    case Kind::TaggedTemplateExpr:
      return node->as<CallNode>().right()->pn_pos.begin;
    case Kind::SetThis:
      return of(node->as<BinaryNode>().right());

    case Kind::CommaExpr: {
      const ListNode& list = node->as<ListNode>();
      return of(list.count() == 2 ? list.last() : list.head());
    }
    case Kind::ConditionalExpr:
      return start(node->as<TernaryNode>().kid1());

    case Kind::CoalesceExpr: {
      // Where the second operand begins.
      const ListNode& list = node->as<ListNode>();
      return list.count() == 2
                 ? skipTrivia(tokenAfter(list.head()) + strlen("??"))
                 : of(list.head());
    }
    case Kind::PowExpr:
      return tokenAfter(node->as<ListNode>().head());
    case Kind::StrictEqExpr:
    case Kind::EqExpr:
    case Kind::StrictNeExpr:
    case Kind::NeExpr:
    case Kind::LtExpr:
    case Kind::LeExpr:
    case Kind::GtExpr:
    case Kind::GeExpr:
    case Kind::InstanceOfExpr:
    case Kind::InExpr:
    case Kind::PrivateInExpr: {
      // V8 has a node for each comparison; this is the outermost one's.
      const ParseNode* left = node->as<ListNode>().head();
      while (left->pn_next && left->pn_next->pn_next) {
        left = left->pn_next;
      }
      return tokenAfter(left);
    }
    case Kind::OrExpr:
    case Kind::AndExpr:
    case Kind::BitOrExpr:
    case Kind::BitXorExpr:
    case Kind::BitAndExpr:
    case Kind::LshExpr:
    case Kind::RshExpr:
    case Kind::UrshExpr:
    case Kind::AddExpr:
    case Kind::SubExpr:
    case Kind::MulExpr:
    case Kind::DivExpr:
    case Kind::ModExpr: {
      const ListNode& list = node->as<ListNode>();
      return list.count() == 2 ? tokenAfter(list.head()) : of(list.head());
    }

    case Kind::PreIncrementExpr:
    case Kind::PreDecrementExpr: {
      // The last token of the operand.
      const ParseNode* operand = node->as<UnaryNode>().kid();
      return operand->isKind(Kind::DotExpr) && !operand->isInParens()
                 ? operand->as<BinaryNode>().right()->pn_pos.begin
                 : lastToken(operand);
    }
    case Kind::PostIncrementExpr:
    case Kind::PostDecrementExpr:
      return tokenAfter(node->as<UnaryNode>().kid());

    default:
      if (node->is<AssignmentNode>()) {
        return tokenAfter(node->as<AssignmentNode>().left());
      }
      return begin(node);
  }
}

// -----------------------------------------------------------------------------
// Operations.

namespace js::frontend {

// V8's bytecode generator, as far as positions go. Those of statements and
// expressions wait for a bytecode that takes them: a statement's for the next
// one, an expression's for the next that can throw. A bytecode without a
// position of its own has that of the last one before it in the code.
//
// What V8 keeps in registers is loaded without a bytecode. That makes no
// difference, since the position of a statement then goes to the bytecode that
// uses the register, unless that has its own.
class MOZ_STACK_CLASS ChromiumPositionGenerator {
  using Role = ChromiumPositions::Role;

  enum class Pending : uint8_t { None, Expression, Statement };
  // Whether something is evaluated for its value.
  enum class Use : uint8_t { Value, Effect };

  // A statement that `break` or `continue` can refer to.
  struct Target {
    enum class Type : uint8_t { Loop, Switch, Label };
    Target* outer;
    Type type;
    TaggedParserAtomIndex label;
    bool hasBreak = false;
    bool hasContinue = false;
  };

  FrontendContext* fc_;
  const ChromiumNodePositions nodes_;
  ChromiumPositions& result_;

  Pending pending_ = Pending::Expression;
  uint32_t pendingPosition_;
  uint32_t current_;
  bool isStrict_;
  // Nothing gets here, and there is no code for it.
  bool dead_ = false;
  bool hasReturn_ = false;
  bool failed_ = false;
  Target* target_ = nullptr;

  // ---- The builder of bytecode.

  void statement(uint32_t position) {
    pending_ = Pending::Statement;
    pendingPosition_ = position;
  }
  void expression(uint32_t position) {
    if (pending_ != Pending::Statement) {
      pending_ = Pending::Expression;
      pendingPosition_ = position;
    }
  }
  void expression(ParseNode* node) { expression(nodes_.of(node)); }

  void takePending() {
    if (!dead_) {
      current_ = pendingPosition_;
    }
    pending_ = Pending::None;
  }
  // A bytecode that has no effects.
  void load() {
    if (pending_ == Pending::Statement) {
      takePending();
    }
  }
  uint32_t operation() {
    if (pending_ != Pending::None) {
      takePending();
    }
    return current_;
  }
  void operation(const ParseNode* node, Role role) {
    record(node, role, operation());
  }
  void record(const ParseNode* node, Role role, uint32_t position) {
    if (!dead_ && !failed_ &&
        !result_.positions_.put(ChromiumPositions::Key{node, role},
                                position)) {
      failed_ = true;
    }
  }
  void jump() {
    load();
    dead_ = true;
  }

  // ---- Statements.

  void visitStatements(ListNode* list) {
    for (ParseNode* node : list->contents()) {
      if (dead_) {
        return;
      }
      visitStatement(node);
    }
  }

  void visitStatement(ParseNode* node) {
    AutoCheckRecursionLimit recursion(fc_);
    if (failed_ || !recursion.checkDontReport(fc_)) {
      failed_ = true;
      return;
    }

    switch (node->getKind()) {
      case Kind::StatementList:
        visitStatements(&node->as<ListNode>());
        return;
      case Kind::LexicalScope:
        visitStatement(node->as<LexicalScopeNode>().scopeBody());
        return;
      case Kind::ExpressionStmt:
        statement(node->pn_pos.begin);
        visit(node->as<UnaryNode>().kid(), Use::Effect);
        return;
      case Kind::VarStmt:
      case Kind::LetDecl:
      case Kind::ConstDecl:
      case Kind::UsingDecl:
      case Kind::AwaitUsingDecl:
        visitDeclarations(&node->as<ListNode>());
        return;
      case Kind::ClassDecl:
        visitClass(&node->as<ClassNode>());
        return;

      case Kind::IfStmt: {
        TernaryNode* branch = &node->as<TernaryNode>();
        statement(node->pn_pos.begin);
        visit(branch->kid1());
        load();
        visitStatement(branch->kid2());
        const bool isDead = dead_;
        dead_ = false;
        if (branch->kid3()) {
          visitStatement(branch->kid3());
          dead_ = dead_ && isDead;
        }
        return;
      }

      case Kind::WhileStmt: {
        ParseNode* condition = node->as<BinaryNode>().left();
        const bool isEndless = isTrue(condition);
        if (!isEndless) {
          visitCondition(condition);
        }
        Target loop{target_, Target::Type::Loop,
                    TaggedParserAtomIndex::null()};
        visitLoopBody(loop, node->as<BinaryNode>().right());
        endLoop(node);
        dead_ = isEndless && !loop.hasBreak;
        return;
      }
      case Kind::DoWhileStmt: {
        Target loop{target_, Target::Type::Loop,
                    TaggedParserAtomIndex::null()};
        visitLoopBody(loop, node->as<BinaryNode>().left());
        ParseNode* condition = node->as<BinaryNode>().right();
        if (isTrue(condition)) {
          endLoop(node);
          dead_ = !loop.hasBreak;
        } else {
          visitCondition(condition);
          endLoop(node);
          dead_ = false;
        }
        return;
      }
      case Kind::ForStmt:
        visitFor(&node->as<ForNode>());
        return;

      case Kind::SwitchStmt:
        visitSwitch(&node->as<SwitchStatement>());
        return;
      case Kind::LabelStmt: {
        LabeledStatement* labeled = &node->as<LabeledStatement>();
        Target label{target_, Target::Type::Label, labeled->label()};
        target_ = &label;
        visitStatement(labeled->statement());
        target_ = label.outer;
        dead_ = dead_ && !label.hasBreak;
        return;
      }
      case Kind::BreakStmt:
      case Kind::ContinueStmt: {
        statement(node->pn_pos.begin);
        jump();
        const bool isBreak = node->isKind(Kind::BreakStmt);
        const TaggedParserAtomIndex label =
            node->as<LoopControlStatement>().label();
        Target* loop = nullptr;
        for (Target* target = target_; target; target = target->outer) {
          if (target->type == Target::Type::Loop) {
            loop = target;
          }
          if (label ? target->type == Target::Type::Label &&
                          target->label == label
                    : target->type == Target::Type::Loop ||
                          (isBreak && target->type == Target::Type::Switch)) {
            if (isBreak) {
              target->hasBreak = true;
            } else if (loop) {
              loop->hasContinue = true;
            }
            break;
          }
        }
        return;
      }

      case Kind::ReturnStmt: {
        ParseNode* value = node->as<UnaryNode>().kid();
        // The body of an arrow function can be an expression.
        statement(value && node->pn_pos.begin == value->pn_pos.begin
                      ? nodes_.of(value)
                      : node->pn_pos.begin);
        if (value) {
          visit(value);
        }
        load();
        dead_ = true;
        hasReturn_ = true;
        return;
      }
      case Kind::ThrowStmt:
        statement(node->pn_pos.begin);
        visit(node->as<UnaryNode>().kid());
        expression(node->pn_pos.begin);
        operation(node, Role::Operate);
        dead_ = true;
        return;

      case Kind::TryStmt: {
        TernaryNode* tryNode = &node->as<TernaryNode>();
        load();
        visitStatement(tryNode->kid1());
        bool isDead = dead_;
        if (tryNode->kid2()) {
          dead_ = false;
          BinaryNode* catchNode =
              &tryNode->kid2()->as<LexicalScopeNode>().scopeBody()->as<
                  BinaryNode>();
          operation();
          if (catchNode->left() && !catchNode->left()->isKind(Kind::Name)) {
            assign(catchNode->left(), catchNode->left());
          }
          visitStatement(catchNode->right());
          isDead = isDead && dead_;
        }
        if (tryNode->kid3()) {
          dead_ = false;
          visitStatement(tryNode->kid3());
          isDead = isDead || dead_;
        }
        dead_ = isDead;
        return;
      }

      case Kind::WithStmt:
        statement(node->pn_pos.begin);
        visit(node->as<BinaryNode>().left());
        operation(node, Role::Operate);
        visitStatement(node->as<BinaryNode>().right());
        return;
      case Kind::DebuggerStmt:
        statement(node->pn_pos.begin);
        operation();
        return;

      case Kind::ExportStmt:
        visitStatement(node->as<UnaryNode>().kid());
        return;
      case Kind::ExportDefaultStmt: {
        ParseNode* value = node->as<BinaryNode>().left();
        if (!value->isKind(Kind::Function) ||
            value->as<FunctionNode>().funbox()->isArrow()) {
          visit(value);
        }
        return;
      }

      default:
        // Functions are declared before, imports and empty statements do
        // nothing.
        return;
    }
  }

  static bool isTrue(ParseNode* node) {
    return node->isKind(Kind::TrueExpr) ||
           (node->isKind(Kind::NumberExpr) &&
            node->as<NumericLiteral>().value() != 0 &&
            !std::isnan(node->as<NumericLiteral>().value()));
  }

  void visitCondition(ParseNode* condition) {
    statement(nodes_.of(condition));
    visit(condition);
    load();
  }

  void visitLoopBody(Target& loop, ParseNode* body) {
    target_ = &loop;
    visitStatement(body);
    target_ = loop.outer;
    if (loop.hasContinue) {
      dead_ = false;
    }
  }

  // The jump back can be interrupted.
  void endLoop(ParseNode* loop) {
    pending_ = Pending::Expression;
    pendingPosition_ = loop->pn_pos.begin;
    operation();
  }

  void visitFor(ForNode* node) {
    TernaryNode* head = node->head();
    Target loop{target_, Target::Type::Loop, TaggedParserAtomIndex::null()};

    if (head->isKind(Kind::ForHead)) {
      if (ParseNode* init = head->kid1()) {
        if (init->is<DeclarationListNode>()) {
          visitStatement(init);
        } else {
          statement(nodes_.ofLoopHead(node));
          visit(init, Use::Effect);
        }
      }
      ParseNode* condition = head->kid2();
      const bool isEndless = !condition || isTrue(condition);
      if (!isEndless) {
        visitCondition(condition);
      }
      visitLoopBody(loop, node->body());
      if (ParseNode* update = head->kid3()) {
        statement(nodes_.of(update));
        visit(update, Use::Effect);
      }
      endLoop(node);
      dead_ = isEndless && !loop.hasBreak;
      return;
    }

    // What is assigned to is a temporary variable if the head declares
    // something, which has its position.
    ParseNode* each = head->kid1();
    ParseNode* declared = nullptr;
    uint32_t eachPosition;
    if (each->is<DeclarationListNode>()) {
      declared = each->as<ListNode>().head();
      if (declared->is<AssignmentNode>()) {
        // for (var name = value in object)
        visitDeclarations(&each->as<ListNode>());
        declared = declared->as<AssignmentNode>().left();
      }
      eachPosition = ChromiumNodePositions::lastToken(declared);
    } else {
      eachPosition = nodes_.of(each);
    }

    statement(nodes_.of(head->kid3()));
    visit(head->kid3());
    operation(node, Role::Iterate);

    statement(eachPosition);
    const bool isForOf = head->isKind(Kind::ForOf);
    if (!isForOf) {
      load();
    }
    operation(node, Role::Next);
    record(node, Role::Suspend, current_);

    statement(eachPosition);
    if (declared) {
      load();
      statement(eachPosition);
      load();
      expression(eachPosition);
      assign(declared, declared);
    } else {
      prepareTarget(each);
      if (!isForOf) {
        expression(eachPosition);
      }
      assign(each, each);
    }

    visitLoopBody(loop, node->body());
    endLoop(node);
    dead_ = false;
    record(node, Role::Close, current_);
  }

  void visitSwitch(SwitchStatement* node) {
    statement(node->pn_pos.begin);
    visit(&node->discriminant());
    load();
    ListNode& cases = node->lexicalForCaseList().scopeBody()->as<ListNode>();
    bool hasDefault = false;
    for (ParseNode* item : cases.contents()) {
      if (ParseNode* test = item->as<CaseClause>().caseExpression()) {
        visit(test);
        operation();
      } else {
        hasDefault = true;
      }
    }
    Target target{target_, Target::Type::Switch,
                  TaggedParserAtomIndex::null()};
    target_ = &target;
    for (ParseNode* item : cases.contents()) {
      dead_ = false;
      visitStatements(item->as<CaseClause>().statementList());
    }
    target_ = target.outer;
    dead_ = dead_ && hasDefault && !target.hasBreak;
  }

  void visitDeclarations(ListNode* list) {
    for (ParseNode* item : list->contents()) {
      if (item->isKind(Kind::AssignExpr)) {
        const uint32_t position = nodes_.ofInitializer(item);
        statement(position);
        visit(item->as<AssignmentNode>().right());
        expression(position);
        ParseNode* target = item->as<AssignmentNode>().left();
        assign(target, target);
      }
    }
  }

  // ---- Assignments.

  static bool isSuper(ParseNode* object) {
    return object->isKind(Kind::SuperBase);
  }

  void visitObject(ParseNode* object) {
    if (isSuper(object)) {
      operation(object, Role::Load);
    } else {
      visit(object);
    }
  }

  // What is evaluated of |target| before the value.
  void prepareTarget(ParseNode* target) {
    switch (target->getKind()) {
      case Kind::DotExpr:
      case Kind::ArgumentsLength:
        visitObject(target->as<BinaryNode>().left());
        return;
      case Kind::PrivateMemberExpr:
        visit(target->as<BinaryNode>().left());
        // The name is a variable, where V8 has the dot.
        expression(nodes_.tokenAfter(target->as<BinaryNode>().left()));
        return;
      case Kind::ElemExpr:
        visitObject(target->as<BinaryNode>().left());
        visit(target->as<BinaryNode>().right());
        return;
      default:
        return;
    }
  }

  // The assignment itself, which is an operation of |owner|.
  void assign(ParseNode* target, ParseNode* owner) {
    switch (target->getKind()) {
      case Kind::ObjectExpr:
        assignObject(&target->as<ListNode>());
        return;
      case Kind::ArrayExpr:
        assignArray(&target->as<ListNode>());
        return;
      case Kind::PrivateMemberExpr:
        operation(owner, Role::Store);
        record(owner, Role::Brand, nodes_.of(target));
        return;
      default:
        operation(owner, Role::Store);
        return;
    }
  }

  static ParseNode* splitDefault(ParseNode** target) {
    if (!(*target)->isKind(Kind::AssignExpr)) {
      return nullptr;
    }
    AssignmentNode* assignment = &(*target)->as<AssignmentNode>();
    *target = assignment->left();
    return assignment->right();
  }

  void assignObject(ListNode* pattern) {
    AutoCheckRecursionLimit recursion(fc_);
    if (failed_ || !recursion.checkDontReport(fc_)) {
      failed_ = true;
      return;
    }

    load();
    ParseNode* first = pattern->head();
    // Reading the first property checks the value otherwise.
    const bool checks =
        !first ||
        (first->isKind(Kind::Spread)
             ? pattern->count() == 1
             : first->is<BinaryNode>() && first->as<BinaryNode>().left()->isKind(
                                              Kind::ComputedName));
    if (checks) {
      expression(pattern);
      operation(pattern, Role::Coerce);
    }

    for (ParseNode* member : pattern->contents()) {
      ParseNode* key = nullptr;
      ParseNode* target;
      if (member->is<UnaryNode>()) {
        // Spread or MutateProto.
        target = member->as<UnaryNode>().kid();
      } else {
        key = member->as<BinaryNode>().left();
        target = member->as<BinaryNode>().right();
      }
      ParseNode* defaultValue = splitDefault(&target);
      expression(target);
      if (key && key->isKind(Kind::ComputedName)) {
        visit(key->as<UnaryNode>().kid());
        operation(key, Role::Key);
      } else if (key && !key->isKind(Kind::ObjectPropertyName)) {
        load();
      }
      prepareTarget(target);
      operation(member, Role::Load);
      record(member, Role::Operate, current_);
      if (member == first && !checks) {
        record(pattern, Role::Coerce, current_);
      }
      if (defaultValue) {
        visit(defaultValue);
      }
      assign(target, target);
    }
  }

  void assignArray(ListNode* pattern) {
    AutoCheckRecursionLimit recursion(fc_);
    if (failed_ || !recursion.checkDontReport(fc_)) {
      failed_ = true;
      return;
    }

    load();
    operation(pattern, Role::Iterate);
    for (ParseNode* element : pattern->contents()) {
      if (element->isKind(Kind::Elision)) {
        operation(element, Role::Next);
        continue;
      }
      if (element->isKind(Kind::Spread)) {
        ParseNode* target = element->as<UnaryNode>().kid();
        expression(element->pn_pos.begin);
        prepareTarget(target);
        operation();
        operation(element, Role::Next);
        assign(target, target);
        continue;
      }
      ParseNode* target = element;
      ParseNode* defaultValue = splitDefault(&target);
      expression(target);
      prepareTarget(target);
      operation(element, Role::Next);
      if (defaultValue) {
        visit(defaultValue);
      }
      assign(target, target);
    }
    operation(pattern, Role::Close);
  }

  // ---- Expressions.

  // Small integers are operands of bytecodes.
  static bool isSmallInteger(ParseNode* node) {
    if (!node->isKind(Kind::NumberExpr)) {
      return false;
    }
    const double value = node->as<NumericLiteral>().value();
    return value >= -1073741824 && value <= 1073741823 &&
           value == std::trunc(value) && !(value == 0 && std::signbit(value));
  }

  static bool isCommutative(Kind kind) {
    return kind == Kind::MulExpr || kind == Kind::BitOrExpr ||
           kind == Kind::BitAndExpr || kind == Kind::BitXorExpr;
  }

  // Whether V8 evaluates a member of a literal at compile time.
  static bool isCompileTimeValue(ParseNode* node) {
    switch (node->getKind()) {
      case Kind::NumberExpr:
      case Kind::StringExpr:
      case Kind::TemplateStringExpr:
      case Kind::TrueExpr:
      case Kind::FalseExpr:
      case Kind::NullExpr:
      case Kind::BigIntExpr:
      case Kind::Elision:
        return true;
      case Kind::NegExpr:
      case Kind::PosExpr:
      case Kind::BitNotExpr:
        return node->as<UnaryNode>().kid()->isKind(Kind::NumberExpr);
      case Kind::NotExpr:
        return isCompileTimeValue(node->as<UnaryNode>().kid());
      case Kind::ArrayExpr:
        for (ParseNode* element : node->as<ListNode>().contents()) {
          if (!isCompileTimeValue(element)) {
            return false;
          }
        }
        return true;
      case Kind::ObjectExpr:
        for (ParseNode* member : node->as<ListNode>().contents()) {
          if (!member->isKind(Kind::PropertyDefinition) ||
              member->as<BinaryNode>().left()->isKind(Kind::ComputedName) ||
              !isCompileTimeValue(member->as<BinaryNode>().right())) {
            return false;
          }
        }
        return true;
      default:
        return false;
    }
  }

  static bool isLiteral(ParseNode* node) {
    switch (node->getKind()) {
      case Kind::NumberExpr:
      case Kind::BigIntExpr:
      case Kind::StringExpr:
      case Kind::TemplateStringExpr:
      case Kind::TrueExpr:
      case Kind::FalseExpr:
      case Kind::NullExpr:
      case Kind::RawUndefinedExpr:
        return true;
      default:
        return false;
    }
  }

  void visit(ParseNode* node, Use use = Use::Value) {
    AutoCheckRecursionLimit recursion(fc_);
    if (failed_ || !recursion.checkDontReport(fc_)) {
      failed_ = true;
      return;
    }

    if (isLiteral(node)) {
      if (use == Use::Value) {
        load();
      }
      return;
    }

    switch (node->getKind()) {
      case Kind::Name:
      case Kind::PrivateName:
        expression(node->pn_pos.begin);
        operation(node, Role::Load);
        return;
      case Kind::ThisExpr:
      case Kind::NewTargetExpr:
        // Fails in the constructor of a derived class.
        operation(node, Role::Load);
        return;
      case Kind::Function:
      case Kind::RegExpExpr:
      case Kind::ImportMetaExpr:
        operation();
        return;
      case Kind::ClassDecl:
        visitClass(&node->as<ClassNode>());
        return;

      case Kind::DotExpr:
      case Kind::ArgumentsLength:
      case Kind::OptionalDotExpr:
      case Kind::ElemExpr:
      case Kind::OptionalElemExpr:
      case Kind::PrivateMemberExpr:
      case Kind::OptionalPrivateMemberExpr:
        visitMember(&node->as<BinaryNode>());
        return;
      case Kind::OptionalChain:
        visit(node->as<UnaryNode>().kid());
        return;

      case Kind::CallExpr:
      case Kind::OptionalCallExpr:
      case Kind::NewExpr:
      case Kind::TaggedTemplateExpr:
      case Kind::SuperCallExpr:
        visitCall(&node->as<CallNode>());
        return;
      case Kind::SetThis:
        visit(node->as<BinaryNode>().right());
        operation(node, Role::Store);
        operation(node, Role::Fields);
        return;
      case Kind::CallImportExpr: {
        BinaryNode* arguments =
            &node->as<BinaryNode>().right()->as<BinaryNode>();
        load();
        visit(arguments->left());
        if (arguments->right() && !arguments->right()->is<NullaryNode>()) {
          visit(arguments->right());
        }
        operation(node, Role::Operate);
        return;
      }

      case Kind::NegExpr:
      case Kind::PosExpr:
      case Kind::BitNotExpr:
        visit(node->as<UnaryNode>().kid());
        expression(node->pn_pos.begin);
        operation(node, Role::Operate);
        return;
      case Kind::NotExpr:
        visit(node->as<UnaryNode>().kid(), use);
        load();
        return;
      case Kind::VoidExpr:
        visit(node->as<UnaryNode>().kid(), Use::Effect);
        load();
        return;
      case Kind::TypeOfNameExpr:
        operation(node->as<UnaryNode>().kid(), Role::Load);
        return;
      case Kind::TypeOfExpr:
        visit(node->as<UnaryNode>().kid());
        load();
        return;
      case Kind::DeleteNameExpr:
        operation(node, Role::Operate);
        return;
      case Kind::DeletePropExpr:
      case Kind::DeleteElemExpr:
      case Kind::DeleteOptionalChainExpr: {
        ParseNode* target = node->as<UnaryNode>().kid();
        if (target->isKind(Kind::OptionalChain)) {
          target = target->as<UnaryNode>().kid();
        }
        switch (target->getKind()) {
          case Kind::DotExpr:
          case Kind::ArgumentsLength:
          case Kind::OptionalDotExpr:
            visitObject(target->as<BinaryNode>().left());
            load();
            break;
          case Kind::ElemExpr:
          case Kind::OptionalElemExpr:
            visitObject(target->as<BinaryNode>().left());
            visit(target->as<BinaryNode>().right());
            break;
          default:
            visit(target, Use::Effect);
            break;
        }
        operation(node, Role::Operate);
        return;
      }
      case Kind::DeleteExpr:
        visit(node->as<UnaryNode>().kid(), Use::Effect);
        load();
        return;

      case Kind::PreIncrementExpr:
      case Kind::PreDecrementExpr:
      case Kind::PostIncrementExpr:
      case Kind::PostDecrementExpr: {
        ParseNode* target = node->as<UnaryNode>().kid();
        if (target->isKind(Kind::CallExpr)) {
          visit(target);
          return;
        }
        prepareTarget(target);
        operation(node, Role::Load);
        operation(node, Role::Operate);
        expression(node);
        assign(target, node);
        return;
      }

      case Kind::OrExpr:
      case Kind::AndExpr:
      case Kind::CoalesceExpr:
        for (ParseNode* operand : node->as<ListNode>().contents()) {
          visit(operand, operand->pn_next ? Use::Value : use);
          if (operand->pn_next) {
            load();
          }
        }
        return;
      case Kind::ConditionalExpr:
        visit(node->as<TernaryNode>().kid1());
        load();
        visit(node->as<TernaryNode>().kid2());
        load();
        visit(node->as<TernaryNode>().kid3());
        return;
      case Kind::CommaExpr:
        for (ParseNode* operand : node->as<ListNode>().contents()) {
          if (operand != node->as<ListNode>().head()) {
            statement(nodes_.of(operand));
          }
          visit(operand, operand->pn_next ? Use::Effect : use);
        }
        return;

      case Kind::PowExpr:
        visitPower(node->as<ListNode>().head());
        return;
      case Kind::StrictEqExpr:
      case Kind::EqExpr:
      case Kind::StrictNeExpr:
      case Kind::NeExpr:
      case Kind::LtExpr:
      case Kind::LeExpr:
      case Kind::GtExpr:
      case Kind::GeExpr:
      case Kind::InstanceOfExpr:
      case Kind::InExpr:
      case Kind::PrivateInExpr:
      case Kind::BitOrExpr:
      case Kind::BitXorExpr:
      case Kind::BitAndExpr:
      case Kind::LshExpr:
      case Kind::RshExpr:
      case Kind::UrshExpr:
      case Kind::AddExpr:
      case Kind::SubExpr:
      case Kind::MulExpr:
      case Kind::DivExpr:
      case Kind::ModExpr:
        visitOperands(&node->as<ListNode>());
        return;

      case Kind::ArrayExpr:
        visitArray(&node->as<ListNode>());
        return;
      case Kind::ObjectExpr:
        visitObjectLiteral(&node->as<ListNode>());
        return;
      case Kind::TemplateStringListExpr:
        visitTemplate(&node->as<ListNode>());
        return;

      case Kind::YieldExpr:
      case Kind::AwaitExpr:
        expression(node->pn_pos.begin);
        if (ParseNode* operand = node->as<UnaryNode>().kid()) {
          visit(operand);
        } else {
          load();
        }
        operation();
        expression(node->pn_pos.begin);
        operation(node, Role::Suspend);
        return;
      case Kind::YieldStarExpr:
        visit(node->as<UnaryNode>().kid());
        operation(node, Role::Iterate);
        operation(node, Role::Next);
        expression(node->pn_pos.begin);
        operation(node, Role::Suspend);
        return;

      default:
        if (node->is<AssignmentNode>()) {
          visitAssignment(&node->as<AssignmentNode>());
        }
        return;
    }
  }

  void visitAssignment(AssignmentNode* node) {
    ParseNode* target = node->left();
    prepareTarget(target);
    switch (node->getKind()) {
      case Kind::AssignExpr:
        visit(node->right());
        break;
      case Kind::CoalesceAssignExpr:
      case Kind::OrAssignExpr:
      case Kind::AndAssignExpr:
        operation(node, Role::Load);
        load();
        visit(node->right());
        break;
      default:
        operation(node, Role::Load);
        if (!isSmallInteger(node->right())) {
          visit(node->right());
        }
        operation(node, Role::Operate);
        break;
    }
    expression(node);
    assign(target, node);
  }

  void visitMember(BinaryNode* node) {
    visitObject(node->left());
    if (node->isKind(Kind::ElemExpr) || node->isKind(Kind::OptionalElemExpr)) {
      visit(node->right());
    }
    expression(node);
    operation(node, Role::Load);
    if (node->isKind(Kind::PrivateMemberExpr) ||
        node->isKind(Kind::OptionalPrivateMemberExpr)) {
      record(node, Role::Brand, current_);
    }
  }

  void visitCall(CallNode* node) {
    ParseNode* callee = node->left();
    ListNode* arguments = &node->right()->as<ListNode>();
    switch (callee->getKind()) {
      case Kind::Name:
        if (!node->isKind(Kind::NewExpr)) {
          record(callee, Role::LoadGlobal,
                 pending_ != Pending::None ? pendingPosition_ : current_);
        }
        visit(callee);
        break;
      case Kind::SuperBase:
        load();
        break;
      default:
        visit(callee);
        break;
    }

    if (node->isKind(Kind::TaggedTemplateExpr)) {
      expression(arguments->pn_pos.begin);
      operation();
    }

    bool hasInnerSpread = false;
    ParseNode* finalSpread = nullptr;
    for (ParseNode* argument : arguments->contents()) {
      if (argument->isKind(Kind::Spread)) {
        if (argument->pn_next) {
          hasInnerSpread = true;
        } else {
          finalSpread = argument;
        }
      }
    }
    if (hasInnerSpread) {
      visitElements(arguments, false);
    } else {
      for (ParseNode* argument : arguments->contents()) {
        if (!argument->isKind(Kind::CallSiteObj)) {
          visit(argument == finalSpread ? argument->as<UnaryNode>().kid()
                                        : argument);
        }
      }
    }

    if (callee->isKind(Kind::SuperBase)) {
      load();
      operation(node, Role::Super);
    }
    expression(node);
    operation(node, Role::Call);
    if (!hasInnerSpread && finalSpread) {
      // The call goes through the argument.
      record(finalSpread, Role::Iterate, current_);
      record(finalSpread, Role::Next, current_);
    }
  }

  // The operators of these are between |operand| and the next one.
  void visitPower(ParseNode* operand) {
    ParseNode* right = operand->pn_next;
    visit(operand);
    if (!right) {
      return;
    }
    if (right->pn_next || !isSmallInteger(right)) {
      visitPower(right);
    }
    expression(nodes_.tokenAfter(operand));
    operation(right, Role::Combine);
  }

  // The other operand of a comparison with a literal that V8 has a bytecode for.
  static ParseNode* comparedWithLiteral(ListNode* list) {
    ParseNode* left = list->head();
    ParseNode* right = left->pn_next;
    const bool isStrict = list->isKind(Kind::StrictEqExpr) ||
                          list->isKind(Kind::StrictNeExpr);
    if (!isStrict && !list->isKind(Kind::EqExpr) &&
        !list->isKind(Kind::NeExpr)) {
      return nullptr;
    }
    auto isTypeof = [](ParseNode* node) {
      return node->isKind(Kind::TypeOfNameExpr) ||
             node->isKind(Kind::TypeOfExpr);
    };
    if (isTypeof(left) && right->isKind(Kind::StringExpr)) {
      return left;
    }
    if (isTypeof(right) && left->isKind(Kind::StringExpr)) {
      return right;
    }
    auto isLiteral = [&](ParseNode* node) {
      return node->isKind(Kind::NullExpr) ||
             node->isKind(Kind::RawUndefinedExpr) ||
             node->isUndefinedLiteral() ||
             (node->isKind(Kind::VoidExpr) &&
              node->as<UnaryNode>().kid()->isKind(Kind::NumberExpr)) ||
             (isStrict && (node->isKind(Kind::TrueExpr) ||
                           node->isKind(Kind::FalseExpr)));
    };
    return isLiteral(right) ? left : isLiteral(left) ? right : nullptr;
  }

  void visitOperands(ListNode* list) {
    ParseNode* left = list->head();
    const bool isComparison = list->isKind(Kind::StrictEqExpr) ||
                              list->isKind(Kind::EqExpr) ||
                              list->isKind(Kind::StrictNeExpr) ||
                              list->isKind(Kind::NeExpr) ||
                              list->isKind(Kind::LtExpr) ||
                              list->isKind(Kind::LeExpr) ||
                              list->isKind(Kind::GtExpr) ||
                              list->isKind(Kind::GeExpr) ||
                              list->isKind(Kind::InstanceOfExpr) ||
                              list->isKind(Kind::InExpr) ||
                              list->isKind(Kind::PrivateInExpr);
    if (isComparison && list->count() == 2) {
      ParseNode* right = left->pn_next;
      if (list->isKind(Kind::PrivateInExpr)) {
        record(right, Role::Brand, nodes_.of(right));
      }
      if (ParseNode* value = comparedWithLiteral(list)) {
        visit(value);
        expression(nodes_.tokenAfter(left));
        operation(right, Role::Combine);
        return;
      }
    }
    const bool isLeftOperand = list->count() == 2 && !isComparison &&
                               isSmallInteger(left) &&
                               !isSmallInteger(left->pn_next) &&
                               isCommutative(list->getKind());
    if (!isLeftOperand) {
      visit(left);
    }
    for (ParseNode* right = left->pn_next; right;
         left = right, right = right->pn_next) {
      if (isComparison || !isSmallInteger(right)) {
        visit(right);
      }
      expression(nodes_.tokenAfter(left));
      operation(right, Role::Combine);
    }
  }

  void visitArray(ListNode* node) { visitElements(node, true); }

  // The elements of an array literal, or arguments that V8 collects in one.
  void visitElements(ListNode* list, bool isLiteral) {
    ParseNode* element = list->head();
    if (element && element->isKind(Kind::Spread)) {
      ParseNode* iterable = element->as<UnaryNode>().kid();
      visit(iterable);
      expression(iterable);
      operation(element, Role::Iterate);
      record(element, Role::Next, current_);
      element = element->pn_next;
      if (element) {
        operation();
      }
    } else {
      operation();
      for (; element && !element->isKind(Kind::Spread);
           element = element->pn_next) {
        if (isCompileTimeValue(element)) {
          continue;
        }
        load();
        visit(element);
        operation();
      }
      if (element) {
        load();
      }
    }

    for (; element; element = element->pn_next) {
      if (element->isKind(Kind::Spread)) {
        ParseNode* iterable = element->as<UnaryNode>().kid();
        expression(iterable);
        visit(iterable);
        expression(iterable);
        operation(element, Role::Iterate);
        operation(element, Role::Next);
      } else {
        if (!element->isKind(Kind::Elision)) {
          visit(element);
        }
        operation();
      }
    }
  }

  static bool isAccessor(ParseNode* member) {
    return member->isKind(Kind::PropertyDefinition) &&
           member->as<PropertyDefinition>().accessorType() !=
               AccessorType::None;
  }

  void visitObjectLiteral(ListNode* node) {
    ParseNode* member = node->head();
    if (!member) {
      operation();
      return;
    }

    const bool clones = member->isKind(Kind::Spread);
    if (clones) {
      visit(member->as<UnaryNode>().kid());
      operation(member, Role::Operate);
      member = member->pn_next;
    } else {
      operation();
    }

    bool hasAccessor = false;
    for (; member; member = member->pn_next) {
      if (member->isKind(Kind::Spread)) {
        break;
      }
      if (member->isKind(Kind::MutateProto)) {
        visitPrototype(member);
        continue;
      }
      ParseNode* key = member->as<BinaryNode>().left();
      ParseNode* value = member->as<BinaryNode>().right();
      if (key->isKind(Kind::ComputedName)) {
        break;
      }
      if (isAccessor(member)) {
        hasAccessor = true;
        continue;
      }
      if (!clones && isCompileTimeValue(value)) {
        continue;
      }
      if (!key->isKind(Kind::ObjectPropertyName) &&
          !key->isKind(Kind::StringExpr)) {
        expression(key);
        load();
      }
      expression(value);
      visit(value);
      operation();
    }
    if (hasAccessor) {
      operation();
    }

    for (; member; member = member->pn_next) {
      if (member->isKind(Kind::Spread)) {
        ParseNode* value = member->as<UnaryNode>().kid();
        expression(value);
        visit(value);
        operation(member, Role::Operate);
        continue;
      }
      if (member->isKind(Kind::MutateProto)) {
        visitPrototype(member);
        continue;
      }
      ParseNode* key = member->as<BinaryNode>().left();
      ParseNode* value = member->as<BinaryNode>().right();
      if (key->isKind(Kind::ComputedName)) {
        visit(key->as<UnaryNode>().kid());
        operation(key, Role::Key);
      } else {
        load();
      }
      expression(value);
      visit(value);
      operation();
    }
  }

  void visitPrototype(ParseNode* member) {
    ParseNode* value = member->as<UnaryNode>().kid();
    if (!value->isKind(Kind::NullExpr)) {
      expression(value);
      visit(value);
      operation();
    }
  }

  void visitTemplate(ListNode* node) {
    expression(node->pn_pos.begin);
    bool hasPrevious = false;
    for (ParseNode* part : node->contents()) {
      if (part->isKind(Kind::TemplateStringExpr)) {
        const bool isEmpty = part->as<NameNode>().atom() ==
                             TaggedParserAtomIndex::WellKnown::empty();
        if (!isEmpty) {
          load();
          if (hasPrevious) {
            operation();
          }
          hasPrevious = true;
        }
        continue;
      }
      visit(part);
      operation(part, Role::Combine);
      if (hasPrevious) {
        operation();
      }
      hasPrevious = true;
    }
  }

  // Whether the scope of a class has an environment. V8 always makes one where
  // the class is in sloppy code.
  bool classHasEnvironment(ClassNode* node) const {
    if (!isStrict_) {
      return true;
    }
    if (node->kid3()->is<LexicalScopeNode>()) {
      // The class's own name.
      LexicalScopeNode* scope = &node->kid3()->as<LexicalScopeNode>();
      if (!scope->isEmptyScope()) {
        for (const auto& name :
             GetScopeDataTrailingNames(scope->scopeBindings())) {
          if (name.closedOver()) {
            return true;
          }
        }
      }
    }
    for (ParseNode* member : node->memberList()->contents()) {
      if (member->isKind(Kind::LexicalScope)) {
        member = member->as<LexicalScopeNode>().scopeBody();
      }
      if (member->isKind(Kind::StaticClassBlock)) {
        continue;
      }
      ParseNode* name = member->as<BinaryNode>().left();
      if (name->isKind(Kind::PrivateName) ||
          (member->isKind(Kind::ClassField)
               ? name->isKind(Kind::ComputedName)
               : member->as<ClassMethod>().method().funbox()
                     ->needsHomeObject())) {
        return true;
      }
    }
    return false;
  }

  void visitClass(ClassNode* node) {
    if (classHasEnvironment(node) &&
        (pending_ == Pending::None ||
         pendingPosition_ < node->pn_pos.begin)) {
      operation();
    }
    const bool wasStrict = isStrict_;
    isStrict_ = true;
    if (ParseNode* heritage = node->heritage()) {
      visit(heritage);
    } else {
      load();
    }
    operation();
    bool hasStatic = false;
    for (ParseNode* member : node->memberList()->contents()) {
      if (member->isKind(Kind::LexicalScope)) {
        member = member->as<LexicalScopeNode>().scopeBody();
      }
      if (member->isKind(Kind::StaticClassBlock)) {
        hasStatic = true;
        continue;
      }
      if (member->isKind(Kind::DefaultConstructor)) {
        continue;
      }
      const bool isField = member->isKind(Kind::ClassField);
      ParseNode* key = member->as<BinaryNode>().left();
      if (isField && member->as<ClassField>().isStatic()) {
        hasStatic = true;
      }
      if (key->isKind(Kind::ComputedName)) {
        ParseNode* value = key->as<UnaryNode>().kid();
        statement(nodes_.of(value));
        visit(value);
        operation(key, Role::Key);
      }
      if (!isField) {
        operation();
      }
    }
    operation(node, Role::Define);
    if (hasStatic) {
      operation(node, Role::Fields);
    }
    isStrict_ = wasStrict;
  }

  // ---- Functions.

  void visitParameters(FunctionNode* node) {
    FunctionBox* funbox = node->funbox();
    if (!funbox->hasParameterExprs && !funbox->hasDestructuringArgs) {
      return;
    }
    for (ParseNode* parameter : node->body()->parameters()) {
      ParseNode* target = parameter;
      if (ParseNode* defaultValue = splitDefault(&target)) {
        load();
        visit(defaultValue);
      }
      load();
      if (!target->isKind(Kind::Name)) {
        assign(target, target);
      }
    }
  }

 public:
  ChromiumPositionGenerator(FrontendContext* fc, const ChromiumSourceText& text,
                            ChromiumPositions& result, uint32_t begin,
                            bool isStrict)
      : fc_(fc),
        nodes_(text),
        result_(result),
        pendingPosition_(begin),
        current_(begin),
        isStrict_(isStrict) {}

  bool run(ParseNode* root) {
    if (!root->is<FunctionNode>()) {
      visitStatement(root);
      return !failed_;
    }

    FunctionNode* function = &root->as<FunctionNode>();
    FunctionBox* funbox = function->funbox();
    if (funbox->isSyntheticFunction()) {
      // The value of a field, or a static block.
      ParseNode* body = function->body()->body();
      while (body->isKind(Kind::LexicalScope)) {
        body = body->as<LexicalScopeNode>().scopeBody();
      }
      if (body->isKind(Kind::StatementList)) {
        for (ParseNode* child : body->as<ListNode>().contents()) {
          visitFieldStatement(child);
        }
      } else {
        visitFieldStatement(body);
      }
      return !failed_;
    }

    if (funbox->isClassConstructor() && !funbox->isDerivedClassConstructor()) {
      operation(function, Role::Fields);
    }
    visitParameters(function);
    if (funbox->isGenerator() || funbox->isAsync()) {
      operation();
    }
    visitStatement(function->body()->body());
    if (funbox->isClassConstructor() && funbox->isDerivedClassConstructor()) {
      // The check for a value that isn't an object, or that `this` exists.
      dead_ = false;
      record(function, Role::Operate,
             hasReturn_ ? function->body()->pn_pos.end : current_);
    }
    return !failed_;
  }

 private:
  void visitFieldStatement(ParseNode* node) {
    if (node->isKind(Kind::ExpressionStmt) &&
        node->as<UnaryNode>().kid()->isKind(Kind::InitExpr)) {
      BinaryNode* init = &node->as<UnaryNode>().kid()->as<BinaryNode>();
      ParseNode* value = init->right();
      statement(nodes_.of(value));
      visit(value);
      operation(init, Role::Store);
      return;
    }
    visitStatement(node);
  }
};

}  // namespace js::frontend

bool ChromiumPositions::compute(FrontendContext* fc,
                                const ChromiumSourceText& text,
                                ParseNode* root, uint32_t begin,
                                bool isStrict) {
  positions_.clearAndCompact();
  ChromiumPositionGenerator generator(fc, text, *this, begin, isStrict);
  if (generator.run(root)) {
    return true;
  }
  positions_.clearAndCompact();
  return false;
}
