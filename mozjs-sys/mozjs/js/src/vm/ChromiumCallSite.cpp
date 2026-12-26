/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "vm/ChromiumCallSite.h"

#include "mozilla/Maybe.h"
#include "mozilla/ScopeExit.h"

#include <algorithm>
#include <cmath>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

#include "builtin/Number.h"  // js::NumberToCString
#include "frontend/CompilationStencil.h"
#include "frontend/FrontendContext.h"
#include "frontend/ModuleSharedContext.h"
#include "frontend/ParseNode.h"
#include "frontend/ParseNodeVisitor.h"
#include "frontend/Parser.h"
#include "frontend/SharedContext.h"
#include "js/CharacterEncoding.h"
#include "js/ColumnNumber.h"          // JS::LimitedColumnNumberOneOrigin
#include "js/friend/ErrorMessages.h"  // js::GetErrorMessage, JSMSG_*
#include "js/CompileOptions.h"
#include "js/Printf.h"                // JS_smprintf
#include "js/Vector.h"
#include "util/PortableMath.h"  // js::NumberDiv, js::NumberMod
#include "util/Text.h"
#include "util/Unicode.h"
#include "vm/BytecodeUtil.h"
#include "vm/ChromiumErrors.h"
#include "vm/FrameIter.h"
#include "vm/Interpreter.h"  // js::CheckIsObjectKind
#include "vm/JSContext.h"
#include "vm/JSFunction.h"
#include "vm/JSScript.h"
#include "vm/ModuleBuilder.h"
#include "vm/Realm.h"
#include "vm/Scope.h"
#include "vm/StringType.h"

#include "vm/JSAtomUtils-inl.h"  // js::PrimitiveValueToId
#include "vm/JSContext-inl.h"
#include "vm/JSObject-inl.h"
#include "vm/JSScript-inl.h"

using namespace js;
using namespace js::frontend;

using JS::UniqueChars;
using mozilla::Maybe;

using Kind = ParseNodeKind;
using TextBuffer = Vector<char16_t, 0, SystemAllocPolicy>;
using OutputBuffer = Vector<char, 64, SystemAllocPolicy>;

// -----------------------------------------------------------------------------
// The program: the running script's text, made into something the parser takes.

namespace {

struct Program {
  TextBuffer text;

  // The index in |text| of the script's |sourceStart|, which identifies the
  // running function among those in |text|.
  size_t scriptStart = 0;

  // Whether that is what the Function constructor made. The script of such a
  // function starts where the source does and not at the parameters.
  bool isDynamicFunction = false;

  // The index in |text| of the first character of the whole source. V8 counts
  // positions from there; it is negative when only a function was taken.
  int64_t origin = 0;
};

enum class Enclosure : uint8_t { None, Parentheses, ObjectMember, ClassMember };

}  // namespace

static bool AppendSource(JSContext* cx, const ScriptSource::DataReader& reader,
                         size_t begin, size_t end, TextBuffer& text) {
  if (begin >= end) {
    return true;
  }
  JSLinearString* string = reader->substring(cx, begin, end);
  if (!string) {
    return false;
  }
  size_t length = string->length();
  size_t old = text.length();
  if (!text.growByUninitialized(length)) {
    ReportOutOfMemory(cx);
    return false;
  }
  CopyChars(text.begin() + old, *string);
  return true;
}

static bool AppendAscii(TextBuffer& text, const char* chars) {
  for (; *chars; chars++) {
    if (!text.append(char16_t(*chars))) {
      return false;
    }
  }
  return true;
}

// -----------------------------------------------------------------------------
// Positions: where V8's parser and bytecode generator place a node.

namespace {

class Positions {
  const char16_t* text_;
  size_t length_;
  int64_t origin_;

  char16_t at(size_t index) const { return index < length_ ? text_[index] : 0; }

  // The index of the next character that is neither white space nor part of a
  // comment.
  size_t skipTrivia(size_t index) const {
    while (index < length_) {
      char16_t ch = text_[index];
      if (unicode::IsSpace(ch)) {
        index++;
      } else if (ch == '/' && at(index + 1) == '/') {
        while (index < length_ && at(index) != '\n' && at(index) != '\r') {
          index++;
        }
      } else if (ch == '/' && at(index + 1) == '*') {
        index += 2;
        while (index < length_ &&
               !(at(index) == '*' && at(index + 1) == '/')) {
          index++;
        }
        index += 2;
      } else {
        break;
      }
    }
    return index;
  }

  // The index of the last character before |index| that is not white space.
  size_t previous(size_t index) const {
    while (index > 0 && unicode::IsSpace(text_[index - 1])) {
      index--;
    }
    return index ? index - 1 : 0;
  }

  // Whether |object| is a call, or a member of what a call returned: V8 parses
  // the rest of such a chain in a function that takes positions differently.
  static bool continuesCall(const ParseNode* object) {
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

 public:
  // No position. V8's kNoSourcePosition, or one that no node has.
  static constexpr int64_t None = INT64_MIN;

  Positions(const char16_t* text, size_t length, int64_t origin)
      : text_(text), length_(length), origin_(origin) {}

  // The token after |node| and the parentheses around it.
  size_t tokenAfter(const ParseNode* node) const {
    size_t index = skipTrivia(node->pn_pos.end);
    while (at(index) == ')') {
      index = skipTrivia(index + 1);
    }
    return index;
  }

  // The start of |node|. That of a function's node is not always its text's.
  static size_t begin(const ParseNode* node) {
    return node->isKind(Kind::Function)
               ? node->as<FunctionNode>().funbox()->extent().toStringStart
               : node->pn_pos.begin;
  }

  // The start of |node|, counting parentheses around it.
  size_t start(const ParseNode* node) const {
    size_t index = begin(node);
    if (node->isInParens()) {
      size_t open = previous(index);
      if (at(open) == '(') {
        return open;
      }
    }
    return index;
  }

  // The start of the initializer of `pattern = initializer` in a declaration.
  int64_t ofInitializer(const AssignmentNode* declarator) const {
    return int64_t(skipTrivia(tokenAfter(declarator->left()) + 1));
  }

  // V8 iterates over a declared pattern through a temporary variable.
  static int64_t ofLoopVariable(const ParseNode* declaration) {
    return -1 - int64_t(declaration->pn_pos.begin) - int64_t(UINT32_MAX);
  }

  bool isPrecededBy(const ParseNode* node, char16_t ch) const {
    size_t index = begin(node);
    return index && at(previous(index)) == ch;
  }

  int64_t of(const ParseNode* node) const;

  // The source positions V8 records while it evaluates an expression. Later
  // bytecodes that have none go by the last one. The first bytecode of a
  // statement takes the statement's position instead of its own.
  struct Recorded {
    int64_t last = None;
    // Only the first bytecode has a position.
    bool onlyFirst = false;
    bool any = false;

    void addBytecode() { any = true; }
    void add(int64_t position) {
      onlyFirst = !any;
      any = true;
      last = position;
    }
    // The last position when the expression starts a statement at |start|.
    int64_t after(int64_t start) const {
      return last == None || onlyFirst ? start : last;
    }
  };
  void record(const ParseNode* node, Recorded& recorded) const;
  void recordPattern(const ParseNode* pattern, Recorded& recorded) const;
  void recordParameter(const ParseNode* parameter, Recorded& recorded) const;
};

}  // namespace

int64_t Positions::of(const ParseNode* node) const {
  switch (node->getKind()) {
    case Kind::OptionalChain:
      return origin_;

    case Kind::DotExpr:
    case Kind::OptionalDotExpr:
    case Kind::ArgumentsLength:
    case Kind::PrivateMemberExpr:
    case Kind::OptionalPrivateMemberExpr: {
      const BinaryNode& access = node->as<BinaryNode>();
      size_t key = access.right()->pn_pos.begin;
      bool optional = node->isKind(Kind::OptionalDotExpr) ||
                      node->isKind(Kind::OptionalPrivateMemberExpr);
      if (!optional && !continuesCall(access.left())) {
        return int64_t(key);
      }
      size_t dot = previous(key);
      return int64_t(optional && dot ? dot - 1 : dot);
    }

    case Kind::ElemExpr:
    case Kind::OptionalElemExpr: {
      size_t bracket = tokenAfter(node->as<BinaryNode>().left());
      if (at(bracket) == '?') {
        bracket = skipTrivia(bracket + 2);
      }
      return int64_t(bracket);
    }

    case Kind::CallExpr: {
      // The name that was called, or else the parenthesis.
      const CallNode& call = node->as<CallNode>();
      const ParseNode* callee = call.left();
      if (!callee->isInParens()) {
        if (callee->isKind(Kind::Name)) {
          return callee->pn_pos.begin;
        }
        if (callee->isKind(Kind::DotExpr) ||
            callee->isKind(Kind::OptionalDotExpr) ||
            callee->isKind(Kind::ArgumentsLength)) {
          return callee->as<BinaryNode>().right()->pn_pos.begin;
        }
      }
      return call.right()->pn_pos.begin;
    }
    case Kind::OptionalCallExpr:
    case Kind::TaggedTemplateExpr:
      return node->as<CallNode>().right()->pn_pos.begin;

    case Kind::CommaExpr: {
      const ListNode& list = node->as<ListNode>();
      return of(list.count() == 2 ? list.last() : list.head());
    }
    case Kind::ConditionalExpr:
      return int64_t(start(node->as<TernaryNode>().kid1()));

    case Kind::CoalesceExpr: {
      const ListNode& list = node->as<ListNode>();
      return list.count() == 2 ? int64_t(start(list.last())) : of(list.head());
    }
    case Kind::PowExpr:
      return int64_t(tokenAfter(node->as<ListNode>().head()));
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
      return int64_t(tokenAfter(left));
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
      return list.count() == 2 ? int64_t(tokenAfter(list.head()))
                               : of(list.head());
    }

    case Kind::PreIncrementExpr:
    case Kind::PreDecrementExpr: {
      // The last token of the operand.
      const ParseNode* operand = node->as<UnaryNode>().kid();
      if (operand->isKind(Kind::DotExpr)) {
        return operand->as<BinaryNode>().right()->pn_pos.begin;
      }
      return operand->isKind(Kind::Name) ? int64_t(operand->pn_pos.begin)
                                         : int64_t(operand->pn_pos.end) - 1;
    }
    case Kind::PostIncrementExpr:
    case Kind::PostDecrementExpr:
      return int64_t(tokenAfter(node->as<UnaryNode>().kid()));

    default:
      if (node->is<AssignmentNode>()) {
        return int64_t(tokenAfter(node->as<AssignmentNode>().left()));
      }
      return int64_t(begin(node));
  }
}

static bool IsPattern(const ParseNode* node) {
  return node->isKind(Kind::ArrayExpr) || node->isKind(Kind::ObjectExpr);
}

static bool IsAccessor(const ParseNode* member) {
  return member->isKind(Kind::PropertyDefinition) &&
         const_cast<ParseNode*>(member)
                 ->as<PropertyDefinition>()
                 .accessorType() != AccessorType::None;
}

// Whether V8 evaluates a literal's member at compile time.
static bool IsCompileTimeValue(const ParseNode* node) {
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
      return IsCompileTimeValue(node->as<UnaryNode>().kid());
    case Kind::ArrayExpr:
      for (const ParseNode* element : node->as<ListNode>().contents()) {
        if (!IsCompileTimeValue(element)) {
          return false;
        }
      }
      return true;
    case Kind::ObjectExpr:
      for (const ParseNode* member : node->as<ListNode>().contents()) {
        if (!member->isKind(Kind::PropertyDefinition) ||
            member->as<BinaryNode>().left()->isKind(Kind::ComputedName) ||
            !IsCompileTimeValue(member->as<BinaryNode>().right())) {
          return false;
        }
      }
      return true;
    default:
      return false;
  }
}

void Positions::record(const ParseNode* node, Recorded& recorded) const {
  switch (node->getKind()) {
    case Kind::Name:
      recorded.add(of(node));
      return;

    case Kind::DotExpr:
    case Kind::OptionalDotExpr:
    case Kind::ArgumentsLength:
    case Kind::PrivateMemberExpr:
    case Kind::OptionalPrivateMemberExpr:
      record(node->as<BinaryNode>().left(), recorded);
      recorded.add(of(node));
      return;
    case Kind::ElemExpr:
    case Kind::OptionalElemExpr:
      record(node->as<BinaryNode>().left(), recorded);
      record(node->as<BinaryNode>().right(), recorded);
      recorded.add(of(node));
      return;

    case Kind::CallExpr:
    case Kind::OptionalCallExpr:
    case Kind::SuperCallExpr:
    case Kind::TaggedTemplateExpr:
    case Kind::NewExpr:
      record(node->as<CallNode>().left(), recorded);
      for (const ParseNode* argument :
           node->as<CallNode>().right()->as<ListNode>().contents()) {
        record(argument, recorded);
      }
      recorded.add(of(node));
      return;

    case Kind::OptionalChain:
    case Kind::NotExpr:
    case Kind::VoidExpr:
    case Kind::TypeOfExpr:
    case Kind::TypeOfNameExpr:
    case Kind::Spread:
      record(node->as<UnaryNode>().kid(), recorded);
      return;
    case Kind::DeletePropExpr:
    case Kind::DeleteElemExpr:
    case Kind::DeleteOptionalChainExpr:
    case Kind::DeleteExpr: {
      const ParseNode* operand = node->as<UnaryNode>().kid();
      if (operand->isKind(Kind::DotExpr) || operand->isKind(Kind::ElemExpr)) {
        record(operand->as<BinaryNode>().left(), recorded);
      } else {
        record(operand, recorded);
      }
      return;
    }

    case Kind::NegExpr:
    case Kind::PosExpr:
    case Kind::BitNotExpr:
      if (IsCompileTimeValue(node)) {
        recorded.addBytecode();
        return;
      }
      [[fallthrough]];
    case Kind::AwaitExpr:
    case Kind::YieldStarExpr:
    case Kind::PreIncrementExpr:
    case Kind::PreDecrementExpr:
    case Kind::PostIncrementExpr:
    case Kind::PostDecrementExpr:
      record(node->as<UnaryNode>().kid(), recorded);
      recorded.add(of(node));
      return;
    case Kind::YieldExpr:
      if (const ParseNode* operand = node->as<UnaryNode>().kid()) {
        record(operand, recorded);
      }
      recorded.add(of(node));
      return;

    case Kind::OrExpr:
    case Kind::AndExpr:
    case Kind::CoalesceExpr:
      for (const ParseNode* operand : node->as<ListNode>().contents()) {
        record(operand, recorded);
      }
      return;
    case Kind::ConditionalExpr:
      record(node->as<TernaryNode>().kid1(), recorded);
      record(node->as<TernaryNode>().kid2(), recorded);
      record(node->as<TernaryNode>().kid3(), recorded);
      return;
    case Kind::CommaExpr: {
      // Each operand after the first starts a statement, whose position the
      // first bytecode of the operand takes in place of its own.
      const ListNode& list = node->as<ListNode>();
      record(list.head(), recorded);
      for (const ParseNode* operand = list.head()->pn_next; operand;
           operand = operand->pn_next) {
        Recorded own;
        record(operand, own);
        recorded.any = true;
        recorded.add(own.after(of(operand)));
      }
      return;
    }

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
    case Kind::PowExpr:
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
      const ParseNode* left = node->as<ListNode>().head();
      if (IsCompileTimeValue(left) && IsCompileTimeValue(left->pn_next) &&
          !left->pn_next->pn_next) {
        recorded.addBytecode();
        return;
      }
      record(left, recorded);
      for (; left->pn_next; left = left->pn_next) {
        record(left->pn_next, recorded);
        recorded.add(int64_t(tokenAfter(left)));
      }
      return;
    }

    case Kind::TemplateStringListExpr:
      for (const ParseNode* part : node->as<ListNode>().contents()) {
        record(part, recorded);
      }
      recorded.add(of(node));
      return;
    case Kind::ArrayExpr:
      recorded.addBytecode();
      if (!IsCompileTimeValue(node)) {
        for (const ParseNode* element : node->as<ListNode>().contents()) {
          record(element, recorded);
        }
      }
      return;
    case Kind::ObjectExpr: {
      // Constant values are part of the literal up to a member that is not.
      bool dynamic = false;
      for (const ParseNode* member : node->as<ListNode>().contents()) {
        if (member->isKind(Kind::Spread)) {
          dynamic = true;
          // V8 clones an object that comes first and creates one otherwise.
          if (member != node->as<ListNode>().head()) {
            recorded.addBytecode();
          }
          record(member, recorded);
          continue;
        }
        recorded.addBytecode();
        if (member->isKind(Kind::MutateProto)) {
          const ParseNode* value = member->as<UnaryNode>().kid();
          if (!value->isKind(Kind::NullExpr)) {
            record(value, recorded);
            recorded.add(of(value));
          }
          continue;
        }
        const ParseNode* key = member->as<BinaryNode>().left();
        const ParseNode* value = member->as<BinaryNode>().right();
        bool computed = key->isKind(Kind::ComputedName);
        if (computed) {
          dynamic = true;
          record(key->as<UnaryNode>().kid(), recorded);
        } else if (IsCompileTimeValue(value) && !dynamic) {
          continue;
        } else if (IsAccessor(member)) {
          continue;
        }
        record(value, recorded);
        recorded.add(of(value));
      }
      return;
    }
    case Kind::ClassDecl:
      if (const ParseNode* heritage = node->as<TernaryNode>().kid2()) {
        record(heritage, recorded);
      }
      recorded.addBytecode();
      return;

    default:
      if (node->is<AssignmentNode>()) {
        const AssignmentNode& assignment = node->as<AssignmentNode>();
        const ParseNode* target = assignment.left();
        if (target->isKind(Kind::DotExpr) || target->isKind(Kind::ElemExpr)) {
          record(target->as<BinaryNode>().left(), recorded);
          if (target->isKind(Kind::ElemExpr)) {
            record(target->as<BinaryNode>().right(), recorded);
          }
        }
        record(assignment.right(), recorded);
        recorded.add(of(node));
        return;
      }
      // A literal, a function or `this`.
      recorded.addBytecode();
      return;
  }
}

void Positions::recordPattern(const ParseNode* pattern,
                              Recorded& recorded) const {
  const ListNode& members = pattern->as<ListNode>();
  if (members.empty() && pattern->isKind(Kind::ObjectExpr)) {
    recorded.add(of(pattern));
  }
  for (const ParseNode* member : members.contents()) {
    const ParseNode* target = member;
    const ParseNode* key = nullptr;
    switch (member->getKind()) {
      case Kind::Elision:
        continue;
      case Kind::Spread:
      case Kind::MutateProto:
        target = member->as<UnaryNode>().kid();
        break;
      case Kind::PropertyDefinition:
      case Kind::Shorthand:
        key = member->as<BinaryNode>().left();
        target = member->as<BinaryNode>().right();
        break;
      default:
        break;
    }
    const ParseNode* defaultValue = nullptr;
    if (target->isKind(Kind::AssignExpr)) {
      defaultValue = target->as<AssignmentNode>().right();
      target = target->as<AssignmentNode>().left();
    }

    recorded.add(member->isKind(Kind::Spread) &&
                         pattern->isKind(Kind::ArrayExpr)
                     ? int64_t(member->pn_pos.begin)
                     : of(target));
    if (key && key->isKind(Kind::ComputedName)) {
      record(key->as<UnaryNode>().kid(), recorded);
    }
    if (target->isKind(Kind::DotExpr) || target->isKind(Kind::ElemExpr)) {
      record(target->as<BinaryNode>().left(), recorded);
      if (target->isKind(Kind::ElemExpr)) {
        record(target->as<BinaryNode>().right(), recorded);
      }
    }
    if (defaultValue) {
      record(defaultValue, recorded);
    }
    if (IsPattern(target)) {
      recordPattern(target, recorded);
    }
  }
}

void Positions::recordParameter(const ParseNode* parameter,
                                Recorded& recorded) const {
  const ParseNode* target = parameter;
  if (parameter->isKind(Kind::AssignExpr)) {
    record(parameter->as<AssignmentNode>().right(), recorded);
    target = parameter->as<AssignmentNode>().left();
  }
  if (IsPattern(target)) {
    recordPattern(target, recorded);
  }
}

// -----------------------------------------------------------------------------
// Finding the running function and the failing operation in the tree.

// Whether constant folding leaves no code for |node|.
static bool IsConstant(const ParseNode* node) {
  if (node->isKind(Kind::AddExpr)) {
    for (const ParseNode* operand : node->as<ListNode>().contents()) {
      if (!IsCompileTimeValue(operand)) {
        return false;
      }
    }
    return true;
  }
  return IsCompileTimeValue(node);
}

namespace {

class FunctionFinder : public ParseNodeVisitor<FunctionFinder> {
  using Base = ParseNodeVisitor<FunctionFinder>;
  const Program& program_;

 public:
  FunctionNode* found = nullptr;

  FunctionFinder(FrontendContext* fc, const Program& program)
      : Base(fc), program_(program) {}

  bool visitFunction(FunctionNode* node) {
    if (found) {
      return true;
    }
    const SourceExtent& extent = node->funbox()->extent();
    if ((program_.isDynamicFunction ? extent.toStringStart
                                    : extent.sourceStart) ==
        program_.scriptStart) {
      found = node;
      return true;
    }
    return Base::visitFunction(node);
  }
};

// The call or `new` expression whose bytecode has a given source note.
class CallFinder : public ParseNodeVisitor<CallFinder> {
  using Base = ParseNodeVisitor<CallFinder>;
  uint32_t offset_;
  bool constructing_;

  // The choices of BytecodeEmitter::getCoordNode, before constant folding.
  bool matches(CallNode* call) const {
    if (constructing_ != call->isKind(Kind::NewExpr)) {
      return false;
    }
    if (constructing_) {
      return call->pn_pos.begin == offset_;
    }
    if (call->right()->pn_pos.begin == offset_) {
      return true;
    }
    ParseNode* callee = call->callee();
    switch (callee->getKind()) {
      case Kind::Name:
        return callee->pn_pos.begin == offset_;
      case Kind::DotExpr:
      case Kind::OptionalDotExpr:
      case Kind::ArgumentsLength:
        return callee->as<BinaryNode>().right()->pn_pos.begin == offset_;
      case Kind::ElemExpr:
      case Kind::OptionalElemExpr: {
        // A constant key was folded to a name.
        ParseNode* key = callee->as<BinaryNode>().right();
        return key->pn_pos.begin == offset_ && IsConstant(key);
      }
      default:
        return false;
    }
  }

  template <bool (Base::*Visit)(CallNode*)>
  bool visitCall(CallNode* call) {
    if (!found && matches(call)) {
      found = call;
    }
    return found || (this->*Visit)(call);
  }

 public:
  CallNode* found = nullptr;

  CallFinder(FrontendContext* fc, uint32_t offset, bool constructing)
      : Base(fc), offset_(offset), constructing_(constructing) {}

  bool visitFunction(FunctionNode* node) { return true; }
  bool visitCallExpr(CallNode* call) {
    return visitCall<&Base::visitCallExpr>(call);
  }
  bool visitOptionalCallExpr(CallNode* call) {
    return visitCall<&Base::visitOptionalCallExpr>(call);
  }
  bool visitTaggedTemplateExpr(CallNode* call) {
    return visitCall<&Base::visitTaggedTemplateExpr>(call);
  }
  bool visitNewExpr(CallNode* call) {
    return visitCall<&Base::visitNewExpr>(call);
  }
};

// An operation compiled to JSOp::CallIter or JSOp::CheckObjCoercible.
struct Site {
  enum class Kind : uint8_t {
    ArraySpread,    // node: Spread
    CallSpread,     // node: Spread, owner: CallNode
    ForOf,          // node: the iterated expression, owner: ForNode
    YieldStar,      // node: YieldStarExpr
    Pattern,        // node: ArrayExpr or ObjectExpr
    ElementUpdate,  // node: ElemExpr
  };
  // Where a pattern takes its value from.
  enum class Source : uint8_t {
    None,
    Assignment,       // owner: AssignmentNode
    Declaration,      // owner: AssignmentNode
    LoopDeclaration,  // owner: DeclarationListNode
    Member,           // Of the enclosing pattern.
    Parameter,        // owner: the parameter
    Other,            // `catch` or the target of a loop.
  };

  Kind kind;
  Source source = Source::None;
  // The async counterpart of an operation that tries both.
  bool async = false;
  // Nothing in the statement is evaluated before this.
  bool startsStatement = false;
  ParseNode* node = nullptr;
  ParseNode* owner = nullptr;
  ParseNode* defaultValue = nullptr;
  // The computed key a nested pattern takes its value from.
  ParseNode* computedKey = nullptr;

  bool isIteration() const {
    return kind != Kind::ElementUpdate &&
           !(kind == Kind::Pattern &&
             node->isKind(ParseNodeKind::ObjectExpr));
  }
};

using SiteVector = Vector<Site, 8, SystemAllocPolicy>;

// Lists the sites of a function in the order in which they were compiled.
class SiteCollector : public ParseNodeVisitor<SiteCollector> {
  using Base = ParseNodeVisitor<SiteCollector>;
  bool isAsync_;
  ParseNode* statementStart_ = nullptr;

  bool add(const Site& site) { return sites.append(site); }

  bool addIteration(Site site, bool async) {
    if (async) {
      // The synchronous method is a fallback that comes first in the code.
      if (!add(site)) {
        return false;
      }
      site.async = true;
    }
    return add(site);
  }

  bool pattern(ParseNode* node, Site::Source source, ParseNode* owner,
               ParseNode* defaultValue = nullptr,
               ParseNode* computedKey = nullptr) {
    AutoCheckRecursionLimit recursion(fc_);
    if (!recursion.check(fc_)) {
      return false;
    }
    if (!add({.kind = Site::Kind::Pattern,
              .source = source,
              .node = node,
              .owner = owner,
              .defaultValue = defaultValue,
              .computedKey = computedKey})) {
      return false;
    }
    for (ParseNode* member : node->as<ListNode>().contents()) {
      ParseNode* target = member;
      ParseNode* keyExpression = nullptr;
      switch (member->getKind()) {
        case Kind::Elision:
          continue;
        case Kind::Spread:
        case Kind::MutateProto:
          target = member->as<UnaryNode>().kid();
          break;
        case Kind::PropertyDefinition:
        case Kind::Shorthand: {
          ParseNode* key = member->as<BinaryNode>().left();
          if (key->isKind(Kind::ComputedName)) {
            keyExpression = key->as<UnaryNode>().kid();
            if (!visit(keyExpression)) {
              return false;
            }
          }
          target = member->as<BinaryNode>().right();
          break;
        }
        default:
          break;
      }
      ParseNode* initializer = nullptr;
      if (target->isKind(Kind::AssignExpr)) {
        initializer = target->as<AssignmentNode>().right();
        target = target->as<AssignmentNode>().left();
      }
      bool nested = IsPattern(target);
      if (!nested && !visit(target)) {
        return false;
      }
      if (initializer && !visit(initializer)) {
        return false;
      }
      if (nested &&
          !pattern(target, Site::Source::Member, node, initializer,
                   keyExpression)) {
        return false;
      }
    }
    return true;
  }

  // Find a `yield*` that is the first thing |value| evaluates.
  void startStatement(ParseNode* value) {
    while (value) {
      if (value->isKind(Kind::AssignExpr) &&
          value->as<AssignmentNode>().left()->isKind(Kind::Name)) {
        value = value->as<AssignmentNode>().right();
      } else if (value->isKind(Kind::YieldStarExpr) &&
                 value->as<UnaryNode>().kid()->isKind(Kind::YieldStarExpr)) {
        value = value->as<UnaryNode>().kid();
      } else {
        break;
      }
    }
    statementStart_ = value;
  }

  bool declarations(DeclarationListNode* list) {
    for (ParseNode* item : list->contents()) {
      if (!item->isKind(Kind::AssignExpr)) {
        continue;
      }
      ParseNode* target = item->as<AssignmentNode>().left();
      ParseNode* value = item->as<AssignmentNode>().right();
      startStatement(value);
      if (!visit(value)) {
        return false;
      }
      if (IsPattern(target) &&
          !pattern(target, Site::Source::Declaration, item)) {
        return false;
      }
    }
    return true;
  }

  bool update(ParseNode* target) {
    if (!visit(target)) {
      return false;
    }
    // A constant string key, unless it is an index, was folded to a name.
    if (target->isKind(Kind::ElemExpr) &&
        !target->as<BinaryNode>().left()->isKind(Kind::SuperBase) &&
        !target->as<BinaryNode>().right()->isKind(Kind::StringExpr)) {
      return add({.kind = Site::Kind::ElementUpdate, .node = target});
    }
    return true;
  }

  bool call(CallNode* node) {
    if (!visit(node->callee())) {
      return false;
    }
    for (ParseNode* argument : node->args()->contents()) {
      if (!argument->isKind(Kind::Spread)) {
        if (!visit(argument)) {
          return false;
        }
        continue;
      }
      if (!visit(argument->as<UnaryNode>().kid()) ||
          !add({.kind = Site::Kind::CallSpread,
                .node = argument,
                .owner = node})) {
        return false;
      }
    }
    return true;
  }

 public:
  SiteVector sites;

  SiteCollector(FrontendContext* fc, bool isAsync)
      : Base(fc), isAsync_(isAsync) {}

  bool collect(FunctionNode* function) {
    for (ParseNode* parameter : function->body()->parameters()) {
      ParseNode* target = parameter;
      if (parameter->isKind(Kind::AssignExpr)) {
        target = parameter->as<AssignmentNode>().left();
        if (!visit(parameter->as<AssignmentNode>().right())) {
          return false;
        }
      }
      if (IsPattern(target) &&
          !pattern(target, Site::Source::Parameter, parameter)) {
        return false;
      }
    }
    return visit(function->body()->body());
  }

  bool visitFunction(FunctionNode* node) { return true; }

  bool visitExpressionStmt(UnaryNode* node) {
    startStatement(node->kid());
    return Base::visitExpressionStmt(node);
  }
  bool visitReturnStmt(UnaryNode* node) {
    startStatement(node->kid());
    return Base::visitReturnStmt(node);
  }

  bool visitVarStmt(DeclarationListNode* node) { return declarations(node); }
  bool visitLetDecl(DeclarationListNode* node) { return declarations(node); }
  bool visitConstDecl(DeclarationListNode* node) { return declarations(node); }

  bool visitAssignExpr(AssignmentNode* node) {
    if (!IsPattern(node->left())) {
      return Base::visitAssignExpr(node);
    }
    return visit(node->right()) &&
           pattern(node->left(), Site::Source::Assignment, node);
  }
#define VISIT_COMPOUND(KIND)                         \
  bool visit##KIND(AssignmentNode* node) {           \
    return update(node->left()) && visit(node->right()); \
  }
  VISIT_COMPOUND(AddAssignExpr)
  VISIT_COMPOUND(SubAssignExpr)
  VISIT_COMPOUND(CoalesceAssignExpr)
  VISIT_COMPOUND(OrAssignExpr)
  VISIT_COMPOUND(AndAssignExpr)
  VISIT_COMPOUND(BitOrAssignExpr)
  VISIT_COMPOUND(BitXorAssignExpr)
  VISIT_COMPOUND(BitAndAssignExpr)
  VISIT_COMPOUND(LshAssignExpr)
  VISIT_COMPOUND(RshAssignExpr)
  VISIT_COMPOUND(UrshAssignExpr)
  VISIT_COMPOUND(MulAssignExpr)
  VISIT_COMPOUND(DivAssignExpr)
  VISIT_COMPOUND(ModAssignExpr)
  VISIT_COMPOUND(PowAssignExpr)
#undef VISIT_COMPOUND
  bool visitPreIncrementExpr(UnaryNode* node) { return update(node->kid()); }
  bool visitPreDecrementExpr(UnaryNode* node) { return update(node->kid()); }
  bool visitPostIncrementExpr(UnaryNode* node) { return update(node->kid()); }
  bool visitPostDecrementExpr(UnaryNode* node) { return update(node->kid()); }

  bool visitCallExpr(CallNode* node) { return call(node); }
  bool visitOptionalCallExpr(CallNode* node) { return call(node); }
  bool visitSuperCallExpr(CallNode* node) { return call(node); }
  bool visitNewExpr(CallNode* node) { return call(node); }

  bool visitArrayExpr(ListNode* node) {
    for (ParseNode* element : node->contents()) {
      bool spread = element->isKind(Kind::Spread);
      if (!visit(spread ? element->as<UnaryNode>().kid() : element)) {
        return false;
      }
      if (spread &&
          !add({.kind = Site::Kind::ArraySpread, .node = element})) {
        return false;
      }
    }
    return true;
  }

  bool visitYieldStarExpr(UnaryNode* node) {
    const bool starts = statementStart_ == node;
    return visit(node->kid()) &&
           addIteration({.kind = Site::Kind::YieldStar,
                         .startsStatement = starts,
                         .node = node},
                        isAsync_);
  }

  bool visitForStmt(ForNode* node) {
    TernaryNode* head = node->head();
    if (head->isKind(Kind::ForHead)) {
      return (!head->kid1() || visit(head->kid1())) &&
             (!head->kid2() || visit(head->kid2())) && visit(node->body()) &&
             (!head->kid3() || visit(head->kid3()));
    }
    if (!visit(head->kid3())) {
      return false;
    }
    if (head->isKind(Kind::ForOf) &&
        !addIteration({.kind = Site::Kind::ForOf,
                       .node = head->kid3(),
                       .owner = node},
                      node->iflags() & JSITER_FORAWAITOF)) {
      return false;
    }
    ParseNode* target = head->kid1();
    if (target->is<DeclarationListNode>()) {
      ParseNode* declared = target->as<DeclarationListNode>().head();
      if (IsPattern(declared) &&
          !pattern(declared, Site::Source::LoopDeclaration, target)) {
        return false;
      }
    } else if (IsPattern(target)) {
      if (!pattern(target, Site::Source::Other, node)) {
        return false;
      }
    } else if (!visit(target)) {
      return false;
    }
    return visit(node->body());
  }

  bool visitCatch(BinaryNode* node) {
    if (node->left() && IsPattern(node->left()) &&
        !pattern(node->left(), Site::Source::Other, node)) {
      return false;
    }
    return visit(node->right());
  }

  bool visitSwitchStmt(SwitchStatement* node) {
    if (!visit(&node->discriminant())) {
      return false;
    }
    ListNode& cases = node->lexicalForCaseList().scopeBody()->as<ListNode>();
    for (ParseNode* item : cases.contents()) {
      ParseNode* test = item->as<CaseClause>().caseExpression();
      if (test && !visit(test)) {
        return false;
      }
    }
    for (ParseNode* item : cases.contents()) {
      if (!visit(item->as<CaseClause>().statementList())) {
        return false;
      }
    }
    return true;
  }
};

}  // namespace

// -----------------------------------------------------------------------------
// The printer.

namespace {

// What the failing operation turned out to be part of.
enum class Hint : uint8_t {
  None,
  Iterator,
  CallAndIterator,
  AsyncIterator,
  CallAndAsyncIterator,
};

struct Printed {
  // Null if no node was found or nothing was printed for it.
  UniqueChars text;
  Hint hint = Hint::None;

  // The node is an assignment to an object pattern, whose value |text| is.
  bool destructuring = false;
  // The name of the property that has the failing position.
  UniqueChars property;

  // The name of the first property of the failing pattern.
  UniqueChars firstProperty;
};

// V8's CallPrinter, for this engine's tree. Until the node at the wanted
// position is found nothing is printed; what is found prints itself.
class CallSitePrinter : public ParseNodeVisitor<CallSitePrinter> {
  using Base = ParseNodeVisitor<CallSitePrinter>;

  const Positions& positions_;
  const ParserAtomsTable& atoms_;
  const char16_t* text_;
  const int64_t position_;
  // The failing bytecode belongs to the spread argument of the call found.
  const bool spreadArgument_;
  const bool isGlobalCode_;
  bool isAsync_;
  // How many blocks of the program are around what is visited.
  size_t blockDepth_ = 0;

  OutputBuffer output_;
  size_t prints_ = 0;
  bool found_ = false;
  bool done_ = false;
  bool isCallError_ = false;
  bool isIteratorError_ = false;
  bool isAsyncIteratorError_ = false;
  bool isDestructuring_ = false;
  ParseNode* destructuredProperty_ = nullptr;

  bool shouldPrint() const { return found_ && !done_; }

  bool print(const char* chars, size_t length) {
    if (!shouldPrint()) {
      return true;
    }
    prints_++;
    return output_.append(chars, length);
  }
  bool print(const char* chars) { return print(chars, strlen(chars)); }

  bool printAtom(TaggedParserAtomIndex atom, bool quote = false) {
    if (!shouldPrint()) {
      return true;
    }
    UniqueChars chars = atoms_.toNewUTF8CharsZ(fc_, atom);
    return chars && (!quote || print("\"")) && print(chars.get()) &&
           (!quote || print("\""));
  }

  bool printNumber(double number) {
    ToCStringBuf buffer;
    return print(NumberToCString(&buffer, number));
  }

  // Print |node| if something was found, or search it.
  bool find(ParseNode* node, bool printNode = false) {
    if (!found_) {
      return visit(node);
    }
    if (printNode) {
      size_t before = prints_;
      if (!visit(node)) {
        return false;
      }
      if (before != prints_) {
        return true;
      }
    }
    return print("(intermediate value)");
  }

  struct Value {
    ParseNode* node = nullptr;
    // A variable V8 introduced. A parameter that is a pattern has no name.
    const char* variable = nullptr;
    // The default value of such a parameter, printed as a conditional.
    ParseNode* parameterDefault = nullptr;
    int64_t position = Positions::None;
  };

  bool findValue(const Value& value, bool printNode) {
    if (value.node) {
      return find(value.node, printNode);
    }
    if (value.parameterDefault) {
      if (!found_) {
        return visit(value.parameterDefault);
      }
      for (size_t i = 0; i < 3; i++) {
        if (!print("(intermediate value)")) {
          return false;
        }
      }
      return true;
    }
    return !found_ || print(value.variable);
  }

  // `target = value`, in which |target| may be a pattern.
  bool assignment(ParseNode* target, const Value& value) {
    bool wasFound = false;
    if (target->isKind(Kind::ObjectExpr)) {
      if (positions_.of(target) == position_) {
        wasFound = !found_;
        found_ = true;
        isDestructuring_ = true;
      } else {
        for (ParseNode* member : target->as<ListNode>().contents()) {
          ParseNode* property = member->is<UnaryNode>()
                                    ? member->as<UnaryNode>().kid()
                                    : member->as<BinaryNode>().right();
          // V8 gives the default value of a shorthand property no position.
          if (member->isKind(Kind::Shorthand) &&
              property->isKind(Kind::AssignExpr)) {
            continue;
          }
          if (positions_.of(property) == position_) {
            wasFound = !found_;
            found_ = true;
            isDestructuring_ = true;
            destructuredProperty_ = member;
            break;
          }
        }
      }
    }
    if (wasFound) {
      if (!findValue(value, true)) {
        return false;
      }
    } else {
      if (found_) {
        return find(target, true);
      }
      if (!find(target)) {
        return false;
      }
      const bool isArray = target->isKind(Kind::ArrayExpr);
      if (isArray && value.position != Positions::None &&
          value.position == position_) {
        isIteratorError_ = true;
        wasFound = !found_;
        found_ = true;
      }
      if (!findValue(value, isArray)) {
        return false;
      }
    }
    if (wasFound) {
      done_ = true;
      found_ = false;
    }
    return true;
  }

  bool assignmentNode(AssignmentNode* node) {
    return assignment(node->left(), {.node = node->right(),
                                     .position = positions_.of(node->right())});
  }

  bool declarations(DeclarationListNode* list) {
    for (ParseNode* item : list->contents()) {
      if (item->isKind(Kind::AssignExpr) &&
          !assignmentNode(&item->as<AssignmentNode>())) {
        return false;
      }
    }
    return true;
  }

  // A property access: `object.key`, `object?.key`, `object[#key]`.
  bool access(BinaryNode* node, bool optional) {
    if (!find(node->left(), true) || (optional && !print("?"))) {
      return false;
    }
    return print(".") && printAtom(node->right()->as<NameNode>().atom());
  }
  bool elementAccess(BinaryNode* node, bool optional) {
    if (!find(node->left(), true)) {
      return false;
    }
    ParseNode* key = node->right();
    if (key->isKind(Kind::StringExpr) || key->isKind(Kind::TemplateStringExpr)) {
      return (!optional || print("?")) && print(".") &&
             printAtom(key->as<NameNode>().atom());
    }
    return (!optional || print("?.")) && print("[") && find(key, true) &&
           print("]");
  }

  // Whether V8's parser folds |node| to a number.
  static Maybe<double> foldNumber(ParseNode* node) {
    switch (node->getKind()) {
      case Kind::NumberExpr:
        return mozilla::Some(node->as<NumericLiteral>().value());
      case Kind::PosExpr:
        return foldNumber(node->as<UnaryNode>().kid());
      case Kind::NegExpr:
        return foldNumber(node->as<UnaryNode>().kid()).map([](double value) {
          return -value;
        });
      case Kind::BitNotExpr:
        return foldNumber(node->as<UnaryNode>().kid()).map([](double value) {
          return double(~JS::ToInt32(value));
        });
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
        Maybe<double> result;
        for (ParseNode* operand : node->as<ListNode>().contents()) {
          Maybe<double> value = foldNumber(operand);
          if (!value) {
            return mozilla::Nothing();
          }
          result = result ? mozilla::Some(
                                compute(node->getKind(), *result, *value))
                          : value;
        }
        return result;
      }
      default:
        return mozilla::Nothing();
    }
  }

  static bool isArithmetic(Kind kind) {
    switch (kind) {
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
        return true;
      default:
        return false;
    }
  }

  static double compute(Kind kind, double left, double right) {
    switch (kind) {
      case Kind::BitOrExpr:
        return JS::ToInt32(left) | JS::ToInt32(right);
      case Kind::BitXorExpr:
        return JS::ToInt32(left) ^ JS::ToInt32(right);
      case Kind::BitAndExpr:
        return JS::ToInt32(left) & JS::ToInt32(right);
      case Kind::LshExpr:
        return int32_t(uint32_t(JS::ToInt32(left))
                       << (JS::ToUint32(right) & 31));
      case Kind::RshExpr:
        return JS::ToInt32(left) >> (JS::ToUint32(right) & 31);
      case Kind::UrshExpr:
        return JS::ToUint32(left) >> (JS::ToUint32(right) & 31);
      case Kind::AddExpr:
        return left + right;
      case Kind::SubExpr:
        return left - right;
      case Kind::MulExpr:
        return left * right;
      case Kind::DivExpr:
        return NumberDiv(left, right);
      case Kind::ModExpr:
        return NumberMod(left, right);
      default:
        MOZ_CRASH("not an arithmetic operator");
    }
  }

  static bool toBoolean(ParseNode* node, const ParserAtomsTable& atoms,
                        bool* result) {
    switch (node->getKind()) {
      case Kind::TrueExpr:
        *result = true;
        return true;
      case Kind::FalseExpr:
      case Kind::NullExpr:
        *result = false;
        return true;
      case Kind::StringExpr:
      case Kind::TemplateStringExpr:
        *result = node->as<NameNode>().atom() !=
                  TaggedParserAtomIndex::WellKnown::empty();
        return true;
      case Kind::NotExpr:
        if (toBoolean(node->as<UnaryNode>().kid(), atoms, result)) {
          *result = !*result;
          return true;
        }
        return false;
      default:
        if (Maybe<double> number = foldNumber(node)) {
          *result = *number != 0 && !std::isnan(*number);
          return true;
        }
        return false;
    }
  }

  bool unary(UnaryNode* node, const char* op) {
    if (shouldPrint()) {
      if (Maybe<double> number = foldNumber(node)) {
        return printNumber(*number);
      }
      bool boolean;
      if (node->isKind(Kind::NotExpr) &&
          toBoolean(node, atoms_, &boolean)) {
        return print(boolean ? "true" : "false");
      }
    }
    return print("(") && print(op) && find(node->kid(), true) && print(")");
  }

  bool count(UnaryNode* node, const char* prefix, const char* postfix) {
    return print("(") && (!*prefix || print(prefix)) &&
           find(node->kid(), true) && (!*postfix || print(postfix)) &&
           print(")");
  }

  // V8 joins operands of the same operator, except for comparisons and `**`.
  bool operation(ListNode* node, const char* op) {
    if (shouldPrint()) {
      if (Maybe<double> number = foldNumber(node)) {
        return printNumber(*number);
      }
    }
    const size_t parenthesis = output_.length();
    if (!print("(")) {
      return false;
    }
    ParseNode* operand = node->head();
    // Leading numbers are computed.
    if (shouldPrint() && foldNumber(operand)) {
      double number = *foldNumber(operand);
      ParseNode* next = operand->pn_next;
      while (next && isArithmetic(node->getKind()) && foldNumber(next)) {
        number = compute(node->getKind(), number, *foldNumber(next));
        next = next->pn_next;
      }
      if (next != operand->pn_next) {
        if (!printNumber(number) || !print(" ") || !print(op) || !print(" ")) {
          return false;
        }
        operand = next;
      }
    }
    if (node->isKind(Kind::AddExpr) && shouldPrint()) {
      // Leading strings are joined, and strings that follow a string.
      bool first = true;
      bool open = false;
      size_t printed = operand == node->head() ? 0 : 1;
      for (; operand; operand = operand->pn_next) {
        const bool isString = operand->isKind(Kind::StringExpr) ||
                              operand->isKind(Kind::TemplateStringExpr);
        if (isString && open) {
          if (!printAtom(operand->as<NameNode>().atom())) {
            return false;
          }
          continue;
        }
        if (open && !print("\"")) {
          return false;
        }
        open = false;
        if (!first && !print(" + ")) {
          return false;
        }
        first = false;
        printed++;
        if (isString) {
          open = true;
          if (!print("\"") || !printAtom(operand->as<NameNode>().atom())) {
            return false;
          }
        } else if (!find(operand, true)) {
          return false;
        }
      }
      if (open && !print("\"")) {
        return false;
      }
      if (printed == 1) {
        // Only strings: a literal.
        output_.erase(output_.begin() + parenthesis);
        return true;
      }
      return print(")");
    }
    for (; operand; operand = operand->pn_next) {
      if (!find(operand, true)) {
        return false;
      }
      if (operand->pn_next && !(print(" ") && print(op) && print(" "))) {
        return false;
      }
    }
    return print(")");
  }

  // Comparisons associate to the left and `!=` is printed as `!(… == …)`.
  bool comparison(ListNode* node, const char* op, bool negated = false) {
    const uint32_t operators = node->count() - 1;
    for (uint32_t i = 0; i < operators; i++) {
      if ((negated && !print("(!")) || !print("(")) {
        return false;
      }
    }
    ParseNode* operand = node->head();
    if (!find(operand, true)) {
      return false;
    }
    while ((operand = operand->pn_next)) {
      if (!print(" ") || !print(op) || !print(" ") || !find(operand, true) ||
          !print(")") || (negated && !print(")"))) {
        return false;
      }
    }
    return true;
  }

  bool exponentiation(ParseNode* operand) {
    if (!operand->pn_next) {
      return find(operand, true);
    }
    return print("(") && find(operand, true) && print(" ** ") &&
           exponentiation(operand->pn_next) && print(")");
  }

  bool arguments(ListNode* list) {
    if (found_) {
      return true;
    }
    for (ParseNode* argument : list->contents()) {
      if (!find(argument)) {
        return false;
      }
    }
    return true;
  }

  // The spread argument of a call or `new` expression at the position.
  Maybe<bool> spreadArgument(CallNode* node) {
    ListNode* list = node->args();
    if (!spreadArgument_ || list->empty() ||
        !list->last()->isKind(Kind::Spread)) {
      return mozilla::Nothing();
    }
    found_ = true;
    bool ok = find(list->last()->as<UnaryNode>().kid(), true);
    done_ = true;
    found_ = false;
    return mozilla::Some(ok);
  }

  bool call(CallNode* node) {
    bool wasFound = false;
    if (positions_.of(node) == position_) {
      if (Maybe<bool> result = spreadArgument(node)) {
        return *result;
      }
      isCallError_ = true;
      wasFound = !found_;
    }
    if (wasFound) {
      found_ = true;
    }
    if (!find(node->callee(), true)) {
      return false;
    }
    if (!wasFound && !isIteratorError_ && !print("(...)")) {
      return false;
    }
    if (!arguments(node->args())) {
      return false;
    }
    if (wasFound) {
      done_ = true;
      found_ = false;
    }
    return true;
  }

  // One "(intermediate value)" for each statement V8 has in the body.
  bool printFunction(FunctionNode* node) {
    const bool isArrow = node->syntaxKind() == FunctionSyntaxKind::Arrow;
    // V8 skips the body of a function that is not about to be called.
    const bool eager = positions_.isPrecededBy(node, '(') ||
                       (isArrow ? !isGlobalCode_ || blockDepth_ > 0
                                : positions_.isPrecededBy(node, '!'));
    if (!eager || !node->body()) {
      return true;
    }
    size_t statements = 0;
    ParseNode* body = node->body()->body()->scopeBody();
    if (body->isKind(Kind::StatementList)) {
      for (ParseNode* statement : body->as<ListNode>().contents()) {
        if (!statement->isKind(Kind::EmptyStmt) &&
            !statement->isKind(Kind::Function)) {
          statements++;
        }
      }
    } else {
      statements = 1;
    }
    for (size_t i = 0; i < statements; i++) {
      if (!print("(intermediate value)")) {
        return false;
      }
    }
    return true;
  }

 public:
  CallSitePrinter(FrontendContext* fc, const Positions& positions,
                  const ParserAtomsTable& atoms, const char16_t* text,
                  int64_t position, bool spreadArgument, bool isGlobalCode)
      : Base(fc),
        positions_(positions),
        atoms_(atoms),
        text_(text),
        position_(position),
        spreadArgument_(spreadArgument),
        isGlobalCode_(isGlobalCode),
        isAsync_(false) {}

  bool run(ParseNode* root, Printed& printed) {
    if (position_ == Positions::None) {
      return true;
    }
    if (root->isKind(Kind::Function)) {
      FunctionNode* function = &root->as<FunctionNode>();
      isAsync_ = function->funbox()->isAsync();
      if (!searchFunction(function)) {
        return false;
      }
    } else if (!visit(root)) {
      return false;
    }

    if (isCallError_) {
      printed.hint = isIteratorError_        ? Hint::CallAndIterator
                     : isAsyncIteratorError_ ? Hint::CallAndAsyncIterator
                                             : Hint::None;
    } else {
      printed.hint = isIteratorError_        ? Hint::Iterator
                     : isAsyncIteratorError_ ? Hint::AsyncIterator
                                             : Hint::None;
    }
    printed.destructuring = isDestructuring_;
    if (destructuredProperty_ &&
        !propertyName(destructuredProperty_, printed.property)) {
      return false;
    }
    if (!output_.empty()) {
      if (!output_.append('\0')) {
        return false;
      }
      printed.text = DuplicateString(output_.begin());
      return bool(printed.text);
    }
    return true;
  }

  // The name of a member of an object pattern, unless it is computed.
  bool propertyName(ParseNode* member, UniqueChars& name) {
    if (member->isKind(Kind::MutateProto)) {
      name = DuplicateString("__proto__");
      return bool(name);
    }
    if (!member->isKind(Kind::PropertyDefinition) &&
        !member->isKind(Kind::Shorthand)) {
      return true;
    }
    ParseNode* key = member->as<BinaryNode>().left();
    if (key->isKind(Kind::NumberExpr)) {
      ToCStringBuf buffer;
      name = DuplicateString(
          NumberToCString(&buffer, key->as<NumericLiteral>().value()));
      return bool(name);
    }
    if (key->isKind(Kind::ObjectPropertyName) ||
        key->isKind(Kind::StringExpr)) {
      name = atoms_.toNewUTF8CharsZ(fc_, key->as<NameNode>().atom());
      return bool(name);
    }
    return true;
  }

  bool searchFunction(FunctionNode* node) {
    if (!node->body()) {
      return true;
    }
    for (ParseNode* parameter : node->body()->parameters()) {
      if (parameter->isKind(Kind::AssignExpr)) {
        AssignmentNode* declared = &parameter->as<AssignmentNode>();
        if (!assignment(declared->left(),
                        {.parameterDefault = declared->right()})) {
          return false;
        }
      } else if (IsPattern(parameter) &&
                 !assignment(parameter, {.variable = ""})) {
        return false;
      }
    }
    return visit(node->body()->body());
  }

  bool visit(ParseNode* node) { return done_ || Base::visit(node); }

  bool visitFunction(FunctionNode* node) {
    return found_ ? printFunction(node) : searchFunction(node);
  }

  bool visitClassDecl(ClassNode* node) {
    if (node->heritage() && !find(node->heritage())) {
      return false;
    }
    for (ParseNode* member : node->memberList()->contents()) {
      if (!found_) {
        // V8 does not search computed names.
        ParseNode* part = member->is<BinaryNode>()
                              ? member->as<BinaryNode>().right()
                              : member;
        if (part && !visit(part)) {
          return false;
        }
        continue;
      }
      if (!member->isKind(Kind::ClassMethod)) {
        continue;
      }
      FunctionSyntaxKind kind =
          member->as<ClassMethod>().method().syntaxKind();
      if (kind != FunctionSyntaxKind::ClassConstructor &&
          kind != FunctionSyntaxKind::DerivedClassConstructor &&
          !print("(intermediate value)")) {
        return false;
      }
    }
    return true;
  }

  // Statements.

  bool visitVarStmt(DeclarationListNode* node) { return declarations(node); }
  bool visitLetDecl(DeclarationListNode* node) { return declarations(node); }
  bool visitConstDecl(DeclarationListNode* node) { return declarations(node); }

  bool visitLexicalScope(LexicalScopeNode* node) {
    blockDepth_++;
    bool ok = Base::visitLexicalScope(node);
    blockDepth_--;
    return ok;
  }

  bool visitForStmt(ForNode* node) {
    TernaryNode* head = node->head();
    if (head->isKind(Kind::ForHead)) {
      return Base::visitForStmt(node);
    }
    blockDepth_++;
    bool ok = visitForInOrOf(node, head);
    blockDepth_--;
    return ok;
  }
  bool visitForInOrOf(ForNode* node, TernaryNode* head) {
    ParseNode* target = head->kid1();
    ParseNode* pattern = nullptr;
    if (target->is<DeclarationListNode>()) {
      ParseNode* declared = target->as<DeclarationListNode>().head();
      if (IsPattern(declared)) {
        pattern = declared;
      }
    } else if (!find(target)) {
      return false;
    }

    bool wasFound = false;
    if (head->isKind(Kind::ForOf) &&
        positions_.of(head->kid3()) == position_) {
      isAsyncIteratorError_ = node->iflags() & JSITER_FORAWAITOF;
      isIteratorError_ = !isAsyncIteratorError_;
      wasFound = !found_;
      found_ = true;
    }
    if (!find(head->kid3(), true)) {
      return false;
    }
    if (wasFound) {
      done_ = true;
      found_ = false;
    }
    if (pattern &&
        !assignment(pattern,
                    {.variable = ".for",
                     .position = Positions::ofLoopVariable(target)})) {
      return false;
    }
    return visit(node->body());
  }

  bool visitCatch(BinaryNode* node) {
    if (node->left() && IsPattern(node->left()) &&
        !assignment(node->left(), {.variable = ".catch"})) {
      return false;
    }
    return visit(node->right());
  }

  // Expressions.

  bool visitName(NameNode* node) { return printAtom(node->atom()); }
  bool visitPrivateName(NameNode* node) { return printAtom(node->atom()); }
  bool visitThisExpr(UnaryNode* node) { return print("this"); }
  bool visitSuperBase(UnaryNode* node) { return true; }
  bool visitNewTargetExpr(NewTargetNode* node) { return print(".new.target"); }
  bool visitImportMetaExpr(BinaryNode* node) { return true; }

  bool visitNumberExpr(NumericLiteral* node) {
    return !shouldPrint() || printNumber(node->value());
  }
  bool visitStringExpr(NameNode* node) { return printAtom(node->atom(), true); }
  bool visitTemplateStringExpr(NameNode* node) {
    return printAtom(node->atom(), true);
  }
  bool visitTrueExpr(BooleanLiteral* node) { return print("true"); }
  bool visitFalseExpr(BooleanLiteral* node) { return print("false"); }
  bool visitNullExpr(NullLiteral* node) { return print("null"); }
  bool visitRawUndefinedExpr(RawUndefinedLiteral* node) {
    return print("undefined");
  }

  bool visitRegExpExpr(RegExpLiteral* node) {
    if (!shouldPrint()) {
      return true;
    }
    // The pattern as it is written, then the flags in V8's order.
    size_t end = node->pn_pos.end;
    while (end > node->pn_pos.begin && text_[end - 1] != '/') {
      end--;
    }
    UniqueChars chars(
        JS::CharsToNewUTF8CharsZ(
            fc_->getAllocator(),
            mozilla::Range(text_ + node->pn_pos.begin,
                           end - node->pn_pos.begin))
            .c_str());
    if (!chars || !print(chars.get())) {
      return false;
    }
    for (const char* flag = "dgilmsuvy"; *flag; flag++) {
      for (size_t i = end; i < node->pn_pos.end; i++) {
        if (text_[i] == char16_t(*flag) && !print(flag, 1)) {
          return false;
        }
      }
    }
    return true;
  }

  bool visitObjectExpr(ListNode* node) {
    if (!print("{")) {
      return false;
    }
    for (ParseNode* member : node->contents()) {
      ParseNode* value = member->is<UnaryNode>()
                             ? member->as<UnaryNode>().kid()
                             : member->as<BinaryNode>().right();
      if (!find(value)) {
        return false;
      }
    }
    return print("}");
  }

  bool visitArrayExpr(ListNode* node) {
    if (!print("[")) {
      return false;
    }
    for (ParseNode* element : node->contents()) {
      if (element != node->head() && !print(",")) {
        return false;
      }
      if (element->isKind(Kind::Spread) && !found_) {
        ParseNode* iterable = element->as<UnaryNode>().kid();
        if (positions_.of(iterable) == position_) {
          found_ = true;
          isIteratorError_ = true;
          bool ok = find(iterable, true);
          done_ = true;
          return ok;
        }
      }
      if (element->isKind(Kind::Elision)) {
        // A hole counts as printed.
        if (!print("")) {
          return false;
        }
        continue;
      }
      if (!find(element, true)) {
        return false;
      }
    }
    return print("]");
  }

  bool visitSpread(UnaryNode* node) {
    return print("(...") && find(node->kid(), true) && print(")");
  }

  bool visitTemplateStringListExpr(ListNode* node) {
    for (ParseNode* part : node->contents()) {
      if (!part->isKind(Kind::TemplateStringExpr) && !find(part, true)) {
        return false;
      }
    }
    return true;
  }

  bool visitAssignExpr(AssignmentNode* node) { return assignmentNode(node); }
#define VISIT_COMPOUND(KIND) \
  bool visit##KIND(AssignmentNode* node) { return assignmentNode(node); }
  VISIT_COMPOUND(AddAssignExpr)
  VISIT_COMPOUND(SubAssignExpr)
  VISIT_COMPOUND(CoalesceAssignExpr)
  VISIT_COMPOUND(OrAssignExpr)
  VISIT_COMPOUND(AndAssignExpr)
  VISIT_COMPOUND(BitOrAssignExpr)
  VISIT_COMPOUND(BitXorAssignExpr)
  VISIT_COMPOUND(BitAndAssignExpr)
  VISIT_COMPOUND(LshAssignExpr)
  VISIT_COMPOUND(RshAssignExpr)
  VISIT_COMPOUND(UrshAssignExpr)
  VISIT_COMPOUND(MulAssignExpr)
  VISIT_COMPOUND(DivAssignExpr)
  VISIT_COMPOUND(ModAssignExpr)
  VISIT_COMPOUND(PowAssignExpr)
#undef VISIT_COMPOUND

  bool visitYieldExpr(UnaryNode* node) {
    return !node->kid() || find(node->kid());
  }
  bool visitYieldStarExpr(UnaryNode* node) {
    if (!found_ && positions_.of(node->kid()) == position_) {
      found_ = true;
      (isAsync_ ? isAsyncIteratorError_ : isIteratorError_) = true;
      if (!print("yield* ")) {
        return false;
      }
    }
    return find(node->kid());
  }
  bool visitAwaitExpr(UnaryNode* node) { return find(node->kid()); }
  bool visitOptionalChain(UnaryNode* node) { return find(node->kid()); }

  bool visitDotExpr(PropertyAccess* node) { return access(node, false); }
  bool visitArgumentsLength(ArgumentsLength* node) {
    return access(node, false);
  }
  bool visitOptionalDotExpr(OptionalPropertyAccess* node) {
    return access(node, true);
  }
  bool visitElemExpr(PropertyByValue* node) {
    return elementAccess(node, false);
  }
  bool visitOptionalElemExpr(OptionalPropertyByValue* node) {
    return elementAccess(node, true);
  }
  bool visitPrivateMemberExpr(PrivateMemberAccess* node) {
    return elementAccess(node, false);
  }
  bool visitOptionalPrivateMemberExpr(OptionalPrivateMemberAccess* node) {
    return elementAccess(node, true);
  }

  bool visitCallExpr(CallNode* node) { return call(node); }
  bool visitOptionalCallExpr(CallNode* node) { return call(node); }
  bool visitTaggedTemplateExpr(CallNode* node) { return call(node); }
  bool visitSuperCallExpr(CallNode* node) {
    if (found_) {
      return print("super") && (isIteratorError_ || print("(...)"));
    }
    return arguments(node->args());
  }
  bool visitSetThis(BinaryNode* node) { return find(node->right(), true); }

  bool visitNewExpr(CallNode* node) {
    bool wasFound = false;
    if (positions_.of(node) == position_) {
      if (Maybe<bool> result = spreadArgument(node)) {
        return *result;
      }
      isCallError_ = true;
      wasFound = !found_;
    }
    if (wasFound) {
      found_ = true;
    }
    if (!find(node->callee(), wasFound || isIteratorError_) ||
        !arguments(node->args())) {
      return false;
    }
    if (wasFound) {
      done_ = true;
      found_ = false;
    }
    return true;
  }

  bool visitConditionalExpr(ConditionalExpression* node) {
    // V8 has one node for `a ? b : c ? d : e`.
    while (true) {
      if (!find(node->kid1()) || !find(node->kid2())) {
        return false;
      }
      ParseNode* last = node->kid3();
      if (!last->isKind(Kind::ConditionalExpr) || last->isInParens()) {
        return find(last);
      }
      node = &last->as<ConditionalExpression>();
    }
  }

  bool visitTypeOfExpr(UnaryNode* node) { return unary(node, "typeof "); }
  bool visitTypeOfNameExpr(UnaryNode* node) { return unary(node, "typeof "); }
  bool visitVoidExpr(UnaryNode* node) { return unary(node, "void "); }
  bool visitDeleteNameExpr(UnaryNode* node) { return unary(node, "delete "); }
  bool visitDeletePropExpr(UnaryNode* node) { return unary(node, "delete "); }
  bool visitDeleteElemExpr(UnaryNode* node) { return unary(node, "delete "); }
  bool visitDeleteOptionalChainExpr(UnaryNode* node) {
    return unary(node, "delete ");
  }
  bool visitDeleteExpr(UnaryNode* node) { return unary(node, "delete "); }
  bool visitNotExpr(UnaryNode* node) { return unary(node, "!"); }
  bool visitBitNotExpr(UnaryNode* node) { return unary(node, "~"); }
  bool visitPosExpr(UnaryNode* node) { return unary(node, "+"); }
  bool visitNegExpr(UnaryNode* node) { return unary(node, "-"); }

  bool visitPreIncrementExpr(UnaryNode* node) { return count(node, "++", ""); }
  bool visitPreDecrementExpr(UnaryNode* node) { return count(node, "--", ""); }
  bool visitPostIncrementExpr(UnaryNode* node) { return count(node, "", "++"); }
  bool visitPostDecrementExpr(UnaryNode* node) { return count(node, "", "--"); }

  bool visitCommaExpr(ListNode* node) { return operation(node, ","); }
  bool visitCoalesceExpr(ListNode* node) { return operation(node, "??"); }
  bool visitOrExpr(ListNode* node) { return operation(node, "||"); }
  bool visitAndExpr(ListNode* node) { return operation(node, "&&"); }
  bool visitBitOrExpr(ListNode* node) { return operation(node, "|"); }
  bool visitBitXorExpr(ListNode* node) { return operation(node, "^"); }
  bool visitBitAndExpr(ListNode* node) { return operation(node, "&"); }
  bool visitLshExpr(ListNode* node) { return operation(node, "<<"); }
  bool visitRshExpr(ListNode* node) { return operation(node, ">>"); }
  bool visitUrshExpr(ListNode* node) { return operation(node, ">>>"); }
  bool visitAddExpr(ListNode* node) { return operation(node, "+"); }
  bool visitSubExpr(ListNode* node) { return operation(node, "-"); }
  bool visitMulExpr(ListNode* node) { return operation(node, "*"); }
  bool visitDivExpr(ListNode* node) { return operation(node, "/"); }
  bool visitModExpr(ListNode* node) { return operation(node, "%"); }
  bool visitPowExpr(ListNode* node) { return exponentiation(node->head()); }

  bool visitStrictEqExpr(ListNode* node) { return comparison(node, "==="); }
  bool visitEqExpr(ListNode* node) { return comparison(node, "=="); }
  bool visitStrictNeExpr(ListNode* node) {
    return comparison(node, "===", true);
  }
  bool visitNeExpr(ListNode* node) { return comparison(node, "==", true); }
  bool visitLtExpr(ListNode* node) { return comparison(node, "<"); }
  bool visitLeExpr(ListNode* node) { return comparison(node, "<="); }
  bool visitGtExpr(ListNode* node) { return comparison(node, ">"); }
  bool visitGeExpr(ListNode* node) { return comparison(node, ">="); }
  bool visitInstanceOfExpr(ListNode* node) {
    return comparison(node, "instanceof");
  }
  bool visitInExpr(ListNode* node) { return comparison(node, "in"); }
  bool visitPrivateInExpr(ListNode* node) { return comparison(node, "in"); }

  bool visitCallImportExpr(BinaryNode* node) {
    if (!print("import(")) {
      return false;
    }
    BinaryNode* spec = &node->right()->as<BinaryNode>();
    if (!find(spec->left(), true)) {
      return false;
    }
    if (!spec->right()->isKind(Kind::PosHolder) &&
        (!print(", ") || !find(spec->right(), true))) {
      return false;
    }
    return print(")");
  }
};

}  // namespace

// -----------------------------------------------------------------------------
// From the failing bytecode to a message.

namespace {

enum class Operation : uint8_t {
  Call,
  Construct,
  IteratorMethod,  // JSOp::CallIter, or the property access before it.
  IteratorNext,    // The call of an iterator's next method.
  Coercible,       // JSOp::CheckObjCoercible.
};

struct Failure {
  Operation operation;
  // The failing bytecode's index among the operations of a SiteCollector.
  size_t site = 0;
  size_t sites = 0;
  bool isIteration = false;
  // Its source note.
  uint32_t line = 0;
  uint32_t column = 0;
};

class CallSiteFinder {
  const Program& program_;
  const Failure& failure_;
  const uint32_t scriptLine_;
  const uint32_t scriptColumn_;
  const bool isFunction_;

  // The index in the program of the failing bytecode's source note.
  uint32_t offset() const {
    size_t index = program_.scriptStart;
    const size_t length = program_.text.length();
    uint32_t line = scriptLine_;
    uint32_t column = scriptColumn_;
    while (line < failure_.line && index < length) {
      char16_t ch = program_.text[index++];
      if (ch == '\n' || ch == 0x2028 || ch == 0x2029 ||
          (ch == '\r' &&
           (index == length || program_.text[index] != '\n'))) {
        line++;
        column = 1;
      }
    }
    return uint32_t(index + (failure_.column - column));
  }

  const Site* selectSite(const SiteVector& sites) const {
    if (sites.length() == failure_.sites) {
      const Site* site = &sites[failure_.site];
      return site->isIteration() == failure_.isIteration ? site : nullptr;
    }
    // Some code was not compiled as it is written. Take the innermost
    // construct of the right kind around the source note.
    const uint32_t position = offset();
    const Site* best = nullptr;
    uint32_t bestLength = UINT32_MAX;
    for (const Site& site : sites) {
      if (site.isIteration() != failure_.isIteration) {
        continue;
      }
      const TokenPos& range = (site.owner ? site.owner : site.node)->pn_pos;
      if (range.begin <= position && position < range.end &&
          range.end - range.begin < bestLength) {
        best = &site;
        bestLength = range.end - range.begin;
      }
    }
    return best;
  }

 public:
  CallSiteFinder(const Program& program, const Failure& failure,
                 uint32_t scriptLine, uint32_t scriptColumn, bool isFunction)
      : program_(program),
        failure_(failure),
        scriptLine_(scriptLine),
        scriptColumn_(scriptColumn),
        isFunction_(isFunction) {}

  // False if the tree could not be searched. |operation| becomes what the
  // failing bytecode is a part of; |async| if it wanted an async iterator.
  bool print(FrontendContext* fc, const ParserAtomsTable& atoms,
             ParseNode* tree, Printed& printed, bool* spreadArgument,
             bool* async);
};

}  // namespace

bool CallSiteFinder::print(FrontendContext* fc, const ParserAtomsTable& atoms,
                           ParseNode* tree, Printed& printed,
                           bool* spreadArgument, bool* async) {
  ParseNode* root = tree;
  bool isAsync = false;
  if (isFunction_) {
    FunctionFinder functions(fc, program_);
    if (!functions.visit(tree) || !functions.found ||
        !functions.found->body()) {
      return false;
    }
    root = functions.found;
    isAsync = functions.found->funbox()->isAsync();
  }

  const Positions positions(program_.text.begin(), program_.text.length(),
                            program_.origin);
  int64_t position = Positions::None;
  Maybe<UniqueChars> firstProperty;

  if (failure_.operation == Operation::Call ||
      failure_.operation == Operation::Construct) {
    CallFinder calls(fc, offset(),
                     failure_.operation == Operation::Construct);
    bool ok;
    if (isFunction_) {
      ok = true;
      for (ParseNode* parameter :
           root->as<FunctionNode>().body()->parameters()) {
        ok = ok && calls.visit(parameter);
      }
      ok = ok && calls.visit(root->as<FunctionNode>().body()->body());
    } else {
      ok = calls.visit(root);
    }
    if (!ok || !calls.found) {
      return false;
    }
    position = positions.of(calls.found);
  } else {
    SiteCollector collector(fc, isAsync);
    if (!(isFunction_ ? collector.collect(&root->as<FunctionNode>())
                      : collector.visit(root))) {
      return false;
    }
    const Site* site = selectSite(collector.sites);
    if (!site) {
      return false;
    }
    *async = site->async;

    Positions::Recorded recorded;
    switch (site->kind) {
      case Site::Kind::ArraySpread:
        position = positions.of(site->node->as<UnaryNode>().kid());
        break;

      case Site::Kind::CallSpread: {
        // V8 passes on a single spread argument in the last place, and makes an
        // array of the arguments otherwise.
        ListNode* arguments = site->owner->as<CallNode>().args();
        bool single = arguments->last() == site->node;
        for (ParseNode* argument : arguments->contents()) {
          if (argument != site->node && argument->isKind(Kind::Spread)) {
            single = false;
          }
        }
        if (single) {
          *spreadArgument = true;
          position = positions.of(site->owner);
        } else {
          position = positions.of(site->node->as<UnaryNode>().kid());
        }
        break;
      }

      case Site::Kind::ForOf:
        positions.record(site->node, recorded);
        position = recorded.after(positions.of(site->node));
        break;

      case Site::Kind::YieldStar:
        positions.record(site->node->as<UnaryNode>().kid(), recorded);
        position = site->startsStatement ? recorded.after(Positions::None)
                                         : recorded.last;
        break;

      case Site::Kind::ElementUpdate:
        return false;

      case Site::Kind::Pattern: {
        ListNode* pattern = &site->node->as<ListNode>();
        if (pattern->isKind(Kind::ArrayExpr)) {
          switch (site->source) {
            case Site::Source::Assignment:
              position = positions.of(site->owner);
              break;
            case Site::Source::Declaration:
              position =
                  positions.ofInitializer(&site->owner->as<AssignmentNode>());
              break;
            case Site::Source::LoopDeclaration:
              position = Positions::ofLoopVariable(site->owner);
              break;
            case Site::Source::Member:
              if (site->computedKey) {
                positions.record(site->computedKey, recorded);
              }
              if (site->defaultValue) {
                positions.record(site->defaultValue, recorded);
              }
              position = recorded.last != Positions::None
                             ? recorded.last
                             : positions.of(site->node);
              break;
            case Site::Source::Parameter:
              // Nothing about a parameter itself has a position.
              for (ParseNode* parameter :
                   root->as<FunctionNode>().body()->parameters()) {
                if (parameter == site->owner) {
                  break;
                }
                positions.recordParameter(parameter, recorded);
              }
              if (site->owner->isKind(Kind::AssignExpr)) {
                positions.record(site->owner->as<AssignmentNode>().right(),
                                 recorded);
              }
              position = recorded.last;
              break;
            case Site::Source::Other:
            case Site::Source::None:
              break;
          }
          break;
        }

        ParseNode* first = pattern->empty() ? nullptr : pattern->head();
        if (!first || first->isKind(Kind::Spread) ||
            (first->is<BinaryNode>() &&
             first->as<BinaryNode>().left()->isKind(Kind::ComputedName))) {
          position = positions.of(site->node);
          break;
        }
        ParseNode* target = first->is<UnaryNode>()
                                ? first->as<UnaryNode>().kid()
                                : first->as<BinaryNode>().right();
        if (target->isKind(Kind::AssignExpr)) {
          target = target->as<AssignmentNode>().left();
        }
        if (target->isKind(Kind::DotExpr) || target->isKind(Kind::ElemExpr)) {
          positions.record(target->as<BinaryNode>().left(), recorded);
          if (target->isKind(Kind::ElemExpr)) {
            positions.record(target->as<BinaryNode>().right(), recorded);
          }
        }
        position = recorded.last != Positions::None ? recorded.last
                                                    : positions.of(target);
        break;
      }
    }

    if (failure_.operation == Operation::IteratorNext &&
        site->kind != Site::Kind::ArraySpread &&
        site->kind != Site::Kind::CallSpread) {
      position = Positions::None;
    }

    if (site->kind == Site::Kind::Pattern &&
        site->node->isKind(Kind::ObjectExpr) &&
        !site->node->as<ListNode>().empty()) {
      CallSitePrinter names(fc, positions, atoms, program_.text.begin(),
                            Positions::None, false, false);
      if (!names.propertyName(site->node->as<ListNode>().head(),
                              printed.firstProperty)) {
        return false;
      }
    }
  }

  // The next method of a spread argument is called by a builtin, so that error
  // is taken for one of the call.
  const bool printArgument =
      *spreadArgument && failure_.operation == Operation::IteratorMethod;
  CallSitePrinter printer(fc, positions, atoms, program_.text.begin(), position,
                          printArgument, !isFunction_);
  return printer.run(root, printed);
}

// Parse |program| and let |use| have the tree: a function that takes a
// FrontendContext*, the ParserAtomsTable and the root node.
template <typename Use>
static bool ParseProgram(JSContext* cx, const Program& program, bool strict,
                         bool isModule, Use use) {
  FrontendContext fc;
  fc.setCurrentJSContext(cx);
  auto clearErrors = mozilla::MakeScopeExit([&] { fc.clearErrors(); });

  JS::CompileOptions options(cx);
  options.setForceFullParse();
  if (strict) {
    options.setForceStrictMode();
  }
  options.allowHTMLComments = !isModule;

  Rooted<CompilationInput> input(cx, CompilationInput(options));
  if (!(isModule ? input.get().initForModule(&fc)
                 : input.get().initForGlobal(&fc))) {
    return false;
  }

  LifoAllocScope allocScope(&cx->tempLifoAlloc());
  NoScopeBindingCache scopeCache;
  CompilationState compilationState(&fc, allocScope, input.get());
  if (!compilationState.init(&fc, &scopeCache)) {
    return false;
  }

  Parser<FullParseHandler, char16_t> parser(
      &fc, options, program.text.begin(), program.text.length(),
      compilationState, /* syntaxParser = */ nullptr);
  if (!parser.checkOptions()) {
    return false;
  }

  ParseNode* tree;
  if (isModule) {
    ModuleBuilder builder(&fc, &parser);
    SourceExtent extent = SourceExtent::makeGlobalExtent(
        program.text.length(), options.lineno,
        JS::LimitedColumnNumberOneOrigin::fromUnlimited(
            JS::ColumnNumberOneOrigin(options.column)));
    ModuleSharedContext modulesc(&fc, options, builder, extent);
    tree = parser.moduleBody(&modulesc).unwrapOr(nullptr);
    if (!tree) {
      return false;
    }
    tree = tree->as<ModuleNode>().body();
  } else {
    tree = parser.parse().unwrapOr(nullptr);
    if (!tree) {
      return false;
    }
  }
  return use(&fc, parser.parserAtoms(), tree);
}

// Longer sources are not parsed as a whole, only the running function.
static constexpr size_t MaxProgramLength = 1024 * 1024;

static bool PrintCallSite(JSContext* cx, HandleScript script,
                          const Failure& failure, Printed& printed,
                          bool* spreadArgument, bool* async) {
  Maybe<ScriptSource::DataReader> loaded;
  bool available;
  if (!script->scriptSource()->tryLoadSource(cx, loaded, &available)) {
    cx->clearPendingException();
    return false;
  }
  if (!available) {
    return false;
  }
  const ScriptSource::DataReader& source = *loaded;

  Rooted<JSFunction*> function(cx, script->function());
  Vector<Enclosure, 3, SystemAllocPolicy> enclosures;
  if (function) {
    bool ok;
    if (function->isMethod() || function->isGetter() || function->isSetter()) {
      ok = enclosures.append(Enclosure::ObjectMember) &&
           enclosures.append(Enclosure::ClassMember);
    } else if (function->isSyntheticFunction()) {
      ok = true;
    } else {
      ok = enclosures.append(Enclosure::Parentheses);
    }
    if (!ok) {
      return false;
    }
  }
  if (source->length() <= MaxProgramLength) {
    if (!enclosures.append(Enclosure::None)) {
      return false;
    }
  }

  bool isModule = false;
  for (ScopeIter scope(script); scope; scope++) {
    isModule = isModule || scope.kind() == ScopeKind::Module;
  }
  for (Enclosure enclosure : enclosures) {
    Program program;
    size_t begin = 0;
    size_t end = source->length();
    const char* prefix = "";
    const char* suffix = "";
    if (enclosure != Enclosure::None) {
      begin = script->toStringStart();
      end = script->toStringEnd();
      suffix = ")";
      if (enclosure == Enclosure::Parentheses) {
        // An arrow function can use what an enclosing method provides.
        prefix = function->isArrow() ? "({m(){(" : "(";
        suffix = function->isArrow() ? "\n)}})" : "\n)";
      } else {
        prefix = enclosure == Enclosure::ObjectMember ? "({" : "(class extends m{";
        suffix = "\n})";
      }
    }
    TextBuffer& text = program.text;
    if (!AppendAscii(text, prefix)) {
      return false;
    }
    if (enclosure == Enclosure::ClassMember) {
      // Declare the private names the member uses.
      TextBuffer body;
      if (!AppendSource(cx, source, begin, end, body)) {
        cx->clearPendingException();
        return false;
      }
      for (size_t i = 0; i < body.length(); i++) {
        if (body[i] != '#') {
          continue;
        }
        size_t nameEnd = i + 1;
        while (nameEnd < body.length() &&
               unicode::IsIdentifierPart(body[nameEnd])) {
          nameEnd++;
        }
        const size_t nameLength = nameEnd - i;
        bool declared = nameLength == 1 || i == 0;
        for (size_t j = 0; !declared && j + nameLength < text.length(); j++) {
          declared = std::equal(body.begin() + i, body.begin() + nameEnd,
                                text.begin() + j) &&
                     text[j + nameLength] == ';';
        }
        if (!declared &&
            (!text.append(body.begin() + i, nameLength) ||
             !text.append(u';'))) {
          return false;
        }
      }
    }
    const size_t start = text.length();
    const size_t scriptStart = script->sourceStart();
    if (!AppendSource(cx, source, begin, scriptStart, text)) {
      cx->clearPendingException();
      return false;
    }
    program.scriptStart = text.length();
    program.isDynamicFunction =
        function && scriptStart == 0 &&
        script->scriptSource()->isFunctionBody();
    program.origin = begin ? INT64_MIN + 1 : int64_t(start);
    if (!AppendSource(cx, source, scriptStart, end, text)) {
      cx->clearPendingException();
      return false;
    }
    if (!AppendAscii(text, suffix)) {
      return false;
    }

    CallSiteFinder finder(program, failure, script->lineno(),
                          script->column().oneOriginValue(), bool(function));
    // The whole program has the directives that make a function strict.
    const bool isProgram = enclosure == Enclosure::None;
    if (ParseProgram(cx, program, script->strict() && !(isProgram && function),
                     isProgram && isModule,
                     [&](FrontendContext* fc, const ParserAtomsTable& atoms,
                         ParseNode* tree) {
                       return finder.print(fc, atoms, tree, printed,
                                           spreadArgument, async);
                     })) {
      return true;
    }
    printed = Printed();
    *spreadArgument = false;
    *async = false;
  }
  return false;
}

// -----------------------------------------------------------------------------
// Private names.

namespace {

// The running function and the classes around it, from the outermost.
class EnclosingClassFinder : public ParseNodeVisitor<EnclosingClassFinder> {
  using Base = ParseNodeVisitor<EnclosingClassFinder>;
  using ClassVector = Vector<ClassNode*, 8, SystemAllocPolicy>;

  uint32_t scriptStart_;
  ClassVector open_;

 public:
  FunctionNode* function = nullptr;
  ClassVector classes;

  EnclosingClassFinder(FrontendContext* fc, uint32_t scriptStart)
      : Base(fc), scriptStart_(scriptStart) {}

  bool visitClassDecl(ClassNode* node) {
    if (function) {
      return true;
    }
    if (!open_.append(node) || !Base::visitClassDecl(node)) {
      return false;
    }
    open_.popBack();
    return true;
  }

  bool visitFunction(FunctionNode* node) {
    if (function) {
      return true;
    }
    if (node->funbox()->extent().sourceStart == scriptStart_) {
      function = node;
      return classes.appendAll(open_);
    }
    return Base::visitFunction(node);
  }
};

// The private names a function uses.
class PrivateNameCollector : public ParseNodeVisitor<PrivateNameCollector> {
  using Base = ParseNodeVisitor<PrivateNameCollector>;
  using NameVector = Vector<NameNode*, 8, SystemAllocPolicy>;

  static NameNode* privateNameOf(ParseNode* node) {
    return node->is<PrivateMemberAccessBase>()
               ? &node->as<PrivateMemberAccessBase>().privateName()
               : nullptr;
  }

 public:
  NameVector used;
  NameVector assigned;

  explicit PrivateNameCollector(FrontendContext* fc) : Base(fc) {}

  bool visit(ParseNode* node) {
    ParseNode* target = nullptr;
    switch (node->getKind()) {
      case Kind::PreIncrementExpr:
      case Kind::PreDecrementExpr:
      case Kind::PostIncrementExpr:
      case Kind::PostDecrementExpr:
        target = node->as<UnaryNode>().kid();
        break;
      default:
        if (node->is<AssignmentNode>()) {
          target = node->as<AssignmentNode>().left();
        }
        break;
    }
    if (target) {
      if (NameNode* name = privateNameOf(target)) {
        if (!assigned.append(name)) {
          return false;
        }
      }
    }
    NameNode* name = privateNameOf(node);
    if (node->isKind(Kind::PrivateInExpr)) {
      name = &node->as<ListNode>().head()->as<NameNode>();
    }
    if (name && !used.append(name)) {
      return false;
    }
    return Base::visit(node);
  }
};

}  // namespace

// Find the member of |node| that declares the private name |name|.
static bool FindPrivateMember(ClassNode* node, TaggedParserAtomIndex name,
                              ChromiumPrivateName& result) {
  for (ParseNode* member : node->memberList()->contents()) {
    if (member->is<LexicalScopeNode>()) {
      member = member->as<LexicalScopeNode>().scopeBody();
    }
    const ParseNode* memberName = nullptr;
    if (member->is<ClassMethod>()) {
      memberName = &member->as<ClassMethod>().name();
    } else if (member->is<ClassField>()) {
      memberName = &member->as<ClassField>().name();
    }
    if (!memberName || !memberName->isKind(Kind::PrivateName) ||
        memberName->as<NameNode>().atom() != name) {
      continue;
    }
    if (member->is<ClassField>()) {
      result.kind = ChromiumPrivateName::Kind::Field;
      result.isStatic = member->as<ClassField>().isStatic();
    } else {
      const ClassMethod& method = member->as<ClassMethod>();
      result.kind = method.accessorType() == AccessorType::None
                        ? ChromiumPrivateName::Kind::Method
                        : ChromiumPrivateName::Kind::Accessor;
      result.isStatic = method.isStatic();
    }
    return true;
  }
  return false;
}

static bool FindPrivateName(FrontendContext* fc, const ParserAtomsTable& atoms,
                            ParseNode* tree, uint32_t scriptStart,
                            const char* description, bool assigned,
                            ChromiumPrivateName& result) {
  EnclosingClassFinder enclosing(fc, scriptStart);
  if (!enclosing.visit(tree) || !enclosing.function ||
      enclosing.classes.empty()) {
    return false;
  }
  PrivateNameCollector names(fc);
  if (!enclosing.function->body() ||
      !names.visit(enclosing.function->body())) {
    return false;
  }

  auto setClassName = [&](ClassNode* node) {
    if (ClassNames* classNames = node->names()) {
      result.className = atoms.toNewUTF8CharsZ(
          fc, classNames->innerBinding()->as<NameNode>().atom());
    }
  };

  // Uses of methods come in the order they are in the text. Prefer one of a
  // class the brand has the name of.
  const bool isMethod = description[0] != '#';
  bool found = false;
  for (NameNode* node : assigned ? names.assigned : names.used) {
    for (size_t i = enclosing.classes.length(); i > 0; i--) {
      ClassNode* declaring = enclosing.classes[i - 1];
      ChromiumPrivateName candidate;
      if (!FindPrivateMember(declaring, node->atom(), candidate)) {
        continue;
      }
      candidate.name = atoms.toNewUTF8CharsZ(fc, node->atom());
      if (!candidate.name) {
        return false;
      }
      if (isMethod ? candidate.kind != ChromiumPrivateName::Kind::Method ||
                         candidate.isStatic
                   : strcmp(candidate.name.get(), description) != 0) {
        break;
      }
      std::swap(result.className, candidate.className);
      setClassName(declaring);
      const bool matches = !isMethod || !*description ||
                           (result.className &&
                            strcmp(result.className.get(), description) == 0);
      if (!found || matches) {
        candidate.className = std::move(result.className);
        result = std::move(candidate);
        found = true;
      }
      if (matches) {
        return true;
      }
      break;
    }
  }
  if (!found) {
    setClassName(enclosing.classes.back());
  }
  return true;
}

bool js::FindChromiumPrivateName(JSContext* cx, const char* description,
                                 bool assigned, ChromiumPrivateName& result) {
  FrameIter iter(cx);
  if (iter.done() || !iter.hasScript() || !iter.script()->function()) {
    return false;
  }
  RootedScript script(cx, iter.script());

  Maybe<ScriptSource::DataReader> loaded;
  bool available;
  if (!script->scriptSource()->tryLoadSource(cx, loaded, &available)) {
    cx->clearPendingException();
    return false;
  }
  if (!available || (*loaded)->length() > MaxProgramLength) {
    return false;
  }
  Program program;
  if (!AppendSource(cx, *loaded, 0, (*loaded)->length(), program.text)) {
    cx->clearPendingException();
    return false;
  }
  bool isModule = false;
  for (ScopeIter scope(script); scope; scope++) {
    isModule = isModule || scope.kind() == ScopeKind::Module;
  }
  return ParseProgram(
      cx, program, /* strict = */ false, isModule,
      [&](FrontendContext* fc, const ParserAtomsTable& atoms, ParseNode* tree) {
        return FindPrivateName(fc, atoms, tree, script->sourceStart(),
                               description, assigned, result);
      });
}

// -----------------------------------------------------------------------------
// The running script's current operation.

static bool IsIteratorCall(JSOp op) {
  return op == JSOp::CallIter || op == JSOp::CallContentIter;
}

// The value a native function was asked to call is not the callee of the
// frame's current operation, which is then something that can be called.
static bool CallsCallable(const FrameIter& iter, JSOp op, jsbytecode* pc) {
  if (iter.isIon()) {
    return false;
  }
  size_t depth;
  switch (op) {
    case JSOp::SpreadCall:
    case JSOp::SpreadEval:
    case JSOp::StrictSpreadEval:
      depth = 3;
      break;
    case JSOp::SpreadNew:
    case JSOp::SpreadSuperCall:
      depth = 4;
      break;
    default:
      depth = GET_ARGC(pc) + 2 + (op == JSOp::New || op == JSOp::NewContent ||
                                  op == JSOp::SuperCall);
      break;
  }
  const size_t slots = iter.numFrameSlots();
  if (depth > slots) {
    return false;
  }
  Value callee = iter.frameSlotValue(slots - depth);
  if (!callee.isObject()) {
    return false;
  }
  const bool constructing = op == JSOp::New || op == JSOp::NewContent ||
                            op == JSOp::SpreadNew || op == JSOp::SuperCall ||
                            op == JSOp::SpreadSuperCall;
  return constructing ? callee.toObject().isConstructor()
                      : callee.toObject().isCallable();
}

// Find what the youngest scripted frame is doing. Returns false if that frame
// does not have the failing operation.
// A proxy that is called can be called itself, but may have a trap that can't;
// |isTrap| tells that case.
static bool FindFailure(JSContext* cx, const FrameIter& iter,
                        MutableHandleScript script, Failure& failure,
                        bool isTrap = false) {
  if (iter.done() || !iter.hasScript() || iter.realm() != cx->realm() ||
      iter.inPrologue()) {
    return false;
  }
  script.set(iter.script());
  if (script->selfHosted()) {
    return false;
  }

  jsbytecode* pc = iter.pc();
  JS::LimitedColumnNumberOneOrigin column;
  failure.line = PCToLineNumber(script, pc, &column);
  failure.column = column.oneOriginValue();

  JSOp op = JSOp(*pc);
  if (op == JSOp::GetElem) {
    // Reading Symbol.iterator is followed by Swap and CallIter.
    jsbytecode* next = GetNextPc(pc);
    if (!script->containsPC(next) || JSOp(*next) != JSOp::Swap) {
      return false;
    }
    pc = GetNextPc(next);
    op = JSOp(*pc);
    if (!IsIteratorCall(op)) {
      return false;
    }
  }

  if (IsInvokeOp(op) && pc == iter.pc() && !isTrap &&
      CallsCallable(iter, op, pc)) {
    return false;
  }
  if (IsInvokeOp(op) && !IsIteratorCall(op)) {
    jsbytecode* next = GetNextPc(pc);
    if (JSOp(*next) == JSOp::CheckIsObj && op == JSOp::Call &&
        CheckIsObjectKind(GET_UINT8(next)) ==
            CheckIsObjectKind::IteratorNext) {
      failure.operation = Operation::IteratorNext;
    } else {
      failure.operation = op == JSOp::New || op == JSOp::NewContent ||
                                  op == JSOp::SpreadNew
                              ? Operation::Construct
                              : Operation::Call;
      return op != JSOp::SuperCall && op != JSOp::SpreadSuperCall;
    }
  } else if (IsIteratorCall(op)) {
    failure.operation = Operation::IteratorMethod;
  } else if (op == JSOp::CheckObjCoercible) {
    failure.operation = Operation::Coercible;
  } else {
    return false;
  }

  failure.isIteration = failure.operation != Operation::Coercible;
  for (jsbytecode* other = script->code(); other < script->codeEnd();
       other = GetNextPc(other)) {
    JSOp otherOp = JSOp(*other);
    if (otherOp != JSOp::CheckObjCoercible && !IsIteratorCall(otherOp)) {
      continue;
    }
    if (failure.operation == Operation::IteratorNext ? other < pc
                                                     : other <= pc) {
      failure.site = failure.sites;
    }
    failure.sites++;
  }
  return failure.sites > 0;
}

UniqueChars js::ChromiumValueDescription(JSContext* cx, HandleValue v) {
  if (v.isNull()) {
    return DuplicateString(cx, "object null");
  }
  if (v.isBoolean()) {
    return DuplicateString(cx, v.toBoolean() ? "boolean true"
                                             : "boolean false");
  }
  if (v.isNumber()) {
    ToCStringBuf buffer;
    return JS_smprintf("number %s", NumberToCString(&buffer, v.toNumber()));
  }
  if (v.isString()) {
    constexpr size_t MaxLength = 100;
    RootedString string(cx, v.toString());
    const bool isLong = string->length() > MaxLength;
    if (isLong) {
      string = NewDependentString(cx, string, 0, MaxLength);
      if (!string) {
        return nullptr;
      }
    }
    UniqueChars chars = EncodeChromiumMessage(cx, string);
    if (!chars) {
      return nullptr;
    }
    return JS_smprintf(isLong ? "string \"%s<...>\"" : "string \"%s\"",
                       chars.get());
  }
  const char* type;
  switch (TypeOfValue(v)) {
    case JSTYPE_UNDEFINED:
      type = "undefined";
      break;
    case JSTYPE_FUNCTION:
      type = "function";
      break;
    case JSTYPE_SYMBOL:
      type = "symbol";
      break;
    case JSTYPE_BIGINT:
      type = "bigint";
      break;
    default:
      type = "object";
      break;
  }
  return DuplicateString(cx, type);
}

void js::ReportChromiumNotCallable(JSContext* cx, HandleValue callee,
                                   bool constructing, bool isTrap) {
  Printed printed;
  {
    FrameIter iter(cx);
    RootedScript script(cx);
    Failure failure;
    if (FindFailure(cx, iter, &script, failure, isTrap)) {
      if (failure.operation == Operation::IteratorMethod && !iter.isIon()) {
        // An object that is not callable.
        RootedValue iterable(
            cx, iter.frameSlotValue(iter.numFrameSlots() - 1));
        ReportChromiumNotIterable(cx, iterable, callee);
        return;
      }
      if (constructing ? failure.operation == Operation::Construct
                       : failure.operation == Operation::Call ||
                             failure.operation == Operation::IteratorNext) {
        bool spreadArgument = false;
        bool async = false;
        PrintCallSite(cx, script, failure, printed, &spreadArgument, &async);
      }
    }
  }
  if (!printed.text) {
    printed.text = ChromiumValueDescription(cx, callee);
    if (!printed.text) {
      return;
    }
  }

  unsigned message = JSMSG_NOT_FUNCTION;
  if (constructing && !isTrap) {
    message = JSMSG_NOT_CONSTRUCTOR;
  } else {
    switch (printed.hint) {
      case Hint::None:
        break;
      case Hint::Iterator:
        message = JSMSG_CHROMIUM_NOT_ITERABLE;
        break;
      case Hint::CallAndIterator:
        message = JSMSG_CHROMIUM_CALL_NOT_ITERABLE;
        break;
      case Hint::AsyncIterator:
        message = JSMSG_CHROMIUM_NOT_ASYNC_ITERABLE;
        break;
      case Hint::CallAndAsyncIterator:
        message = JSMSG_CHROMIUM_CALL_NOT_ASYNC_ITERABLE;
        break;
    }
  }
  JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr, message,
                           printed.text.get());
}

void js::ReportChromiumNotIterable(JSContext* cx, HandleValue iterable,
                                   HandleValue method) {
  Printed printed;
  bool spreadArgument = false;
  bool async = false;
  {
    FrameIter iter(cx);
    RootedScript script(cx);
    Failure failure;
    if (FindFailure(cx, iter, &script, failure) &&
        failure.operation == Operation::IteratorMethod) {
      PrintCallSite(cx, script, failure, printed, &spreadArgument, &async);
    } else if (script && script->selfHosted() && script->function() &&
               iterable.isNullOrUndefined()) {
      JSAtom* name = script->function()->fullExplicitName();
      if (name && StringEqualsAscii(name, "fromEntries")) {
        JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
                                  JSMSG_CHROMIUM_NOT_ITERABLE,
                                  iterable.isNull() ? "null" : "undefined");
        return;
      }
    }
  }
  if (async) {
    // The async method exists but is not callable.
    UniqueChars text = ChromiumValueDescription(cx, method);
    if (text) {
      JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr, JSMSG_NOT_FUNCTION,
                               text.get());
    }
    return;
  }
  if (spreadArgument && !iterable.isNullOrUndefined()) {
    JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
                              JSMSG_CHROMIUM_SPREAD_NOT_ITERABLE);
    return;
  }
  if (!printed.text) {
    printed.text = ChromiumValueDescription(cx, iterable);
    if (!printed.text) {
      return;
    }
  }

  const char* value = iterable.isNull() ? "null" : "undefined";
  if (spreadArgument) {
    JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr,
                             JSMSG_CHROMIUM_SPREAD_NULLISH, printed.text.get(),
                             value);
    return;
  }
  if (printed.destructuring && iterable.isNullOrUndefined()) {
    JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr,
                             JSMSG_CHROMIUM_DESTRUCTURE_PROPERTY,
                             "Symbol(Symbol.iterator)", printed.text.get(),
                             value);
    return;
  }

  unsigned message;
  switch (printed.hint) {
    case Hint::None:
      message = JSMSG_CHROMIUM_NULL_ITERATOR;
      break;
    case Hint::Iterator:
      message = JSMSG_CHROMIUM_NOT_ITERABLE;
      break;
    case Hint::CallAndIterator:
      message = JSMSG_CHROMIUM_CALL_NOT_ITERABLE;
      break;
    case Hint::AsyncIterator:
      message = JSMSG_CHROMIUM_NOT_ASYNC_ITERABLE;
      break;
    case Hint::CallAndAsyncIterator:
      message = JSMSG_CHROMIUM_CALL_NOT_ASYNC_ITERABLE;
      break;
  }
  JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr, message,
                           printed.text.get());
}

void js::ReportChromiumNotCoercible(JSContext* cx, HandleValue v) {
  MOZ_ASSERT(v.isNullOrUndefined());
  const char* value = v.isNull() ? "null" : "undefined";

  Printed printed;
  {
    FrameIter iter(cx);
    if (!iter.done() && iter.hasScript() && !iter.isIon()) {
      // `object[key] += 1` checks its operands in this order: KEY OBJECT.
      jsbytecode* next = GetNextPc(iter.pc());
      if (JSOp(*iter.pc()) == JSOp::CheckObjCoercible &&
          JSOp(*next) == JSOp::Swap &&
          JSOp(*GetNextPc(next)) == JSOp::ToPropertyKey) {
        RootedValue key(cx, iter.frameSlotValue(iter.numFrameSlots() - 2));
        RootedId id(cx);
        if (key.isPrimitive()) {
          if (PrimitiveValueToId<CanGC>(cx, key, &id)) {
            ReportIsNullOrUndefinedForPropertyAccess(cx, v, JSDVG_SEARCH_STACK,
                                                     id);
          }
          return;
        }
      }
    }
    RootedScript script(cx);
    Failure failure;
    if (FindFailure(cx, iter, &script, failure) &&
        failure.operation == Operation::Coercible) {
      bool spreadArgument = false;
      bool async = false;
      PrintCallSite(cx, script, failure, printed, &spreadArgument, &async);
    }
  }

  if (!printed.destructuring) {
    if (printed.firstProperty) {
      JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr,
                               JSMSG_CHROMIUM_NULL_PROPERTY, value,
                               printed.firstProperty.get());
    } else {
      JS_ReportErrorNumberASCII(cx, GetErrorMessage, nullptr,
                                JSMSG_CHROMIUM_NULL_PROPERTIES, value);
    }
    return;
  }

  if (!printed.text) {
    printed.text = ChromiumValueDescription(cx, v);
    if (!printed.text) {
      return;
    }
  }
  if (const char* property = printed.firstProperty
                                 ? printed.firstProperty.get()
                                 : printed.property.get()) {
    JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr,
                             JSMSG_CHROMIUM_DESTRUCTURE_PROPERTY, property,
                             printed.text.get(), value);
  } else {
    JS_ReportErrorNumberUTF8(cx, GetErrorMessage, nullptr,
                             JSMSG_CHROMIUM_DESTRUCTURE, printed.text.get(),
                             value);
  }
}
