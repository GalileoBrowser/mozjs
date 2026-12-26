/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "frontend/NameFunctions.h"

#include "mozilla/ScopeExit.h"
#include "mozilla/Sprintf.h"

#include "frontend/ParseNode.h"
#include "frontend/ParseNodeVisitor.h"
#include "frontend/ParserAtom.h"  // ParserAtomsTable
#include "frontend/SharedContext.h"
#include "util/Poison.h"
#include "util/StringBuilder.h"
#include "util/Unicode.h"
#include "mozilla/Maybe.h"
#include "js/Vector.h"
#include "frontend/ChromiumPositions.h"

using namespace js;
using namespace js::frontend;

namespace {

class NameResolver : public ParseNodeVisitor<NameResolver> {
  using Base = ParseNodeVisitor;

  static const size_t MaxParents = 100;

  FrontendContext* fc_;
  ParserAtomsTable& parserAtoms_;
  TaggedParserAtomIndex prefix_;

  // Number of nodes in the parents array.
  size_t nparents_;

  // Stack of ParseNodes from the root to the current node.
  // Only elements 0..nparents_ are initialized.
  MOZ_INIT_OUTSIDE_CTOR
  ParseNode* parents_[MaxParents];

  // When naming a function, the buffer where the name is built.
  // When we are not under resolveFun, buf_ is empty.
  StringBuilder buf_;

  /* Test whether a ParseNode represents a function invocation */
  bool isCall(ParseNode* pn) {
    return pn && pn->isKind(ParseNodeKind::CallExpr);
  }

  /*
   * Append a reference to a property named |name| to |buf_|. If |name| is
   * a proper identifier name, then we append '.name'; otherwise, we
   * append '["name"]'.
   *
   * Note that we need the IsIdentifier check for atoms from both
   * ParseNodeKind::Name nodes and ParseNodeKind::String nodes:
   * given code like a["b c"], the front end will produce a ParseNodeKind::Dot
   * with a ParseNodeKind::Name child whose name contains spaces.
   */
  bool appendPropertyReference(TaggedParserAtomIndex name) {
    if (parserAtoms_.isIdentifier(name)) {
      return buf_.append('.') && buf_.append(parserAtoms_, name);
    }

    /* Quote the string as needed. */
    UniqueChars source = parserAtoms_.toQuotedString(name);
    if (!source) {
      ReportOutOfMemory(fc_);
      return false;
    }
    return buf_.append('[') &&
           buf_.append(source.get(), strlen(source.get())) && buf_.append(']');
  }

  /* Append a number to buf_. */
  bool appendNumber(double n) {
    char number[30];
    int digits = SprintfLiteral(number, "%g", n);
    return buf_.append(number, digits);
  }

  // Append "[<n>]" to buf_, referencing a property named by a numeric literal.
  bool appendNumericPropertyReference(double n) {
    return buf_.append("[") && appendNumber(n) && buf_.append(']');
  }

  /*
   * Walk over the given ParseNode, attempting to convert it to a stringified
   * name that represents where the function is being assigned to.
   *
   * |*foundName| is set to true if a name is found for the expression.
   */
  bool nameExpression(ParseNode* n, bool* foundName) {
    AutoCheckRecursionLimit recursion(fc_);
    if (!recursion.check(fc_)) {
      return false;
    }

    switch (n->getKind()) {
      case ParseNodeKind::ArgumentsLength:
      case ParseNodeKind::DotExpr: {
        PropertyAccess* prop = &n->as<PropertyAccess>();
        if (!nameExpression(&prop->expression(), foundName)) {
          return false;
        }
        if (!*foundName) {
          return true;
        }
        return appendPropertyReference(prop->right()->as<NameNode>().atom());
      }

      case ParseNodeKind::Name:
      case ParseNodeKind::PrivateName: {
        *foundName = true;
        return buf_.append(parserAtoms_, n->as<NameNode>().atom());
      }

      case ParseNodeKind::ThisExpr:
        *foundName = true;
        return buf_.append("this");

      case ParseNodeKind::ElemExpr: {
        PropertyByValue* elem = &n->as<PropertyByValue>();
        if (!nameExpression(&elem->expression(), foundName)) {
          return false;
        }
        if (!*foundName) {
          return true;
        }
        if (!buf_.append('[') || !nameExpression(elem->right(), foundName)) {
          return false;
        }
        if (!*foundName) {
          return true;
        }
        return buf_.append(']');
      }

      case ParseNodeKind::NumberExpr:
        *foundName = true;
        return appendNumber(n->as<NumericLiteral>().value());

      default:
        // We're confused as to what to call this function.
        *foundName = false;
        return true;
    }
  }

  /*
   * When naming an anonymous function, the process works loosely by walking
   * up the AST and then translating that to a string. The stringification
   * happens from some far-up assignment and then going back down the parse
   * tree to the function definition point.
   *
   * This function will walk up the parse tree, gathering relevant nodes used
   * for naming, and return the assignment node if there is one. The provided
   * array and size will be filled in, and the returned node could be nullptr
   * if no assignment is found. The first element of the array will be the
   * innermost node relevant to naming, and the last element will be the
   * outermost node.
   */
  ParseNode* gatherNameable(ParseNode** nameable, size_t* size) {
    MOZ_ASSERT(nparents_ > 0);
    MOZ_ASSERT(parents_[nparents_ - 1]->is<FunctionNode>());

    *size = 0;

    for (int pos = nparents_ - 2; pos >= 0; pos--) {
      ParseNode* cur = parents_[pos];
      if (cur->is<AssignmentNode>()) {
        return cur;
      }

      switch (cur->getKind()) {
        case ParseNodeKind::PrivateName:
        case ParseNodeKind::Name:
          return cur;  // found the initialized declaration
        case ParseNodeKind::ThisExpr:
          return cur;  // setting a property of 'this'
        case ParseNodeKind::Function:
          return nullptr;  // won't find an assignment or declaration

        case ParseNodeKind::ReturnStmt:
          // Normally the relevant parent of a node is its direct parent, but
          // sometimes with code like:
          //
          //    var foo = (function() { return function() {}; })();
          //
          // the outer function is just a helper to create a scope for the
          // returned function. Hence the name of the returned function should
          // actually be 'foo'.  This loop sees if the current node is a
          // ParseNodeKind::Return, and if there is a direct function
          // call we skip to that.
          for (int tmp = pos - 1; tmp > 0; tmp--) {
            if (isDirectCall(tmp, cur)) {
              pos = tmp;
              break;
            }
            if (isCall(cur)) {
              // Don't skip too high in the tree.
              break;
            }
            cur = parents_[tmp];
          }
          break;

        case ParseNodeKind::PropertyDefinition:
        case ParseNodeKind::Shorthand:
          // Record the ParseNodeKind::PropertyDefinition/Shorthand but skip the
          // ParseNodeKind::Object so we're not flagged as a contributor.
          pos--;
          [[fallthrough]];

        default:
          // Save any other nodes we encounter on the way up.
          MOZ_ASSERT(*size < MaxParents);
          nameable[(*size)++] = cur;
          break;
      }
    }

    return nullptr;
  }

  /*
   * Resolve the name of a function. If the function already has a name
   * listed, then it is skipped. Otherwise an intelligent name is guessed to
   * assign to the function's displayAtom field.
   */
  [[nodiscard]] bool resolveFun(FunctionNode* funNode,
                                TaggedParserAtomIndex* retId) {
    MOZ_ASSERT(funNode != nullptr);

    FunctionBox* funbox = funNode->funbox();

    MOZ_ASSERT(buf_.empty());
    auto resetBuf = mozilla::MakeScopeExit([&] { buf_.clear(); });

    *retId = TaggedParserAtomIndex::null();

    // If the function already has a name, use that.
    if (funbox->displayAtom()) {
      if (!prefix_) {
        *retId = funbox->displayAtom();
        return true;
      }
      if (!buf_.append(parserAtoms_, prefix_) || !buf_.append('/') ||
          !buf_.append(parserAtoms_, funbox->displayAtom())) {
        return false;
      }
      *retId = buf_.finishParserAtom(parserAtoms_, fc_);
      return !!*retId;
    }

    // If a prefix is specified, then it is a form of namespace.
    if (prefix_) {
      if (!buf_.append(parserAtoms_, prefix_) || !buf_.append('/')) {
        return false;
      }
    }

    // Gather all nodes relevant to naming.
    ParseNode* toName[MaxParents];
    size_t size;
    ParseNode* assignment = gatherNameable(toName, &size);

    // If the function is assigned to something, then that is very relevant.
    if (assignment) {
      // e.g, foo = function() {}
      if (assignment->is<AssignmentNode>()) {
        assignment = assignment->as<AssignmentNode>().left();
      }
      bool foundName = false;
      if (!nameExpression(assignment, &foundName)) {
        return false;
      }
      if (!foundName) {
        return true;
      }
    }

    // Other than the actual assignment, other relevant nodes to naming are
    // those in object initializers and then particular nodes marking a
    // contribution.
    for (int pos = size - 1; pos >= 0; pos--) {
      ParseNode* node = toName[pos];

      if (node->isKind(ParseNodeKind::PropertyDefinition) ||
          node->isKind(ParseNodeKind::Shorthand)) {
        ParseNode* left = node->as<BinaryNode>().left();
        if (left->isKind(ParseNodeKind::ObjectPropertyName) ||
            left->isKind(ParseNodeKind::StringExpr)) {
          // Here we handle two cases:
          // 1) ObjectPropertyName category, e.g `foo: function() {}`
          // 2) StringExpr category, e.g `"foo": function() {}`
          if (!appendPropertyReference(left->as<NameNode>().atom())) {
            return false;
          }
        } else if (left->isKind(ParseNodeKind::NumberExpr)) {
          // This case handles Number expression Anonymous Functions
          // for example:  `{ 10: function() {} }`.
          if (!appendNumericPropertyReference(
                  left->as<NumericLiteral>().value())) {
            return false;
          }
        } else if (left->isKind(ParseNodeKind::ComputedName) &&
                   (left->as<UnaryNode>().kid()->isKind(
                        ParseNodeKind::StringExpr) ||
                    left->as<UnaryNode>().kid()->isKind(
                        ParseNodeKind::NumberExpr)) &&
                   node->as<PropertyDefinition>().accessorType() ==
                       AccessorType::None) {
          // In this branch we handle computed property with string
          // or numeric literal:
          // e.g, `{ ["foo"]: function(){} }`, and `{ [10]: function() {} }`.
          //
          // Note we only handle the names that are known at compile time,
          // so if we have `var x = "foo"; ({ [x]: function(){} })`, we don't
          // handle that here, it's handled at runtime by JSOp::SetFunName.
          // The accessor type of the property must be AccessorType::None,
          // given getters and setters need prefix and we cannot handle it here.
          ParseNode* kid = left->as<UnaryNode>().kid();
          if (kid->isKind(ParseNodeKind::StringExpr)) {
            if (!appendPropertyReference(kid->as<NameNode>().atom())) {
              return false;
            }
          } else {
            MOZ_ASSERT(kid->isKind(ParseNodeKind::NumberExpr));
            if (!appendNumericPropertyReference(
                    kid->as<NumericLiteral>().value())) {
              return false;
            }
          }
        } else {
          MOZ_ASSERT(left->isKind(ParseNodeKind::ComputedName) ||
                     left->isKind(ParseNodeKind::BigIntExpr));
        }
      } else {
        // Don't have consecutive '<' characters, and also don't start
        // with a '<' character.
        if (!buf_.empty() && buf_.getChar(buf_.length() - 1) != '<' &&
            !buf_.append('<')) {
          return false;
        }
      }
    }

    // functions which are "genuinely anonymous" but are contained in some
    // other namespace are rather considered as "contributing" to the outer
    // function, so give them a contribution symbol here.
    if (!buf_.empty() && buf_.getChar(buf_.length() - 1) == '/' &&
        !buf_.append('<')) {
      return false;
    }

    if (buf_.empty()) {
      return true;
    }

    *retId = buf_.finishParserAtom(parserAtoms_, fc_);
    if (!*retId) {
      return false;
    }

    // Skip assigning the guessed name if the function has a (dynamically)
    // computed inferred name.
    if (!funNode->isDirectRHSAnonFunction()) {
      funbox->setGuessedAtom(*retId);
    }
    return true;
  }

  /*
   * Tests whether parents_[pos] is a function call whose callee is cur.
   * This is the case for functions which do things like simply create a scope
   * for new variables and then return an anonymous function using this scope.
   */
  bool isDirectCall(int pos, ParseNode* cur) {
    return pos >= 0 && isCall(parents_[pos]) &&
           parents_[pos]->as<BinaryNode>().left() == cur;
  }

 public:
  [[nodiscard]] bool visitFunction(FunctionNode* pn) {
    TaggedParserAtomIndex savedPrefix = prefix_;
    TaggedParserAtomIndex newPrefix;
    if (!resolveFun(pn, &newPrefix)) {
      return false;
    }

    // If a function looks like (function(){})() where the parent node
    // of the definition of the function is a call, then it shouldn't
    // contribute anything to the namespace, so don't bother updating
    // the prefix to whatever was returned.
    if (!isDirectCall(nparents_ - 2, pn)) {
      prefix_ = newPrefix;
    }

    bool ok = Base::visitFunction(pn);

    prefix_ = savedPrefix;
    return ok;
  }

  // Skip this type of node. It never contains functions.
  [[nodiscard]] bool visitCallSiteObj(CallSiteNode* callSite) {
    // This node only contains internal strings or undefined and an array -- no
    // user-controlled expressions.
    return true;
  }

  // Skip walking the list of string parts, which never contains functions.
  [[nodiscard]] bool visitTaggedTemplateExpr(BinaryNode* taggedTemplate) {
    ParseNode* tag = taggedTemplate->left();

    // The leading expression, e.g. |tag| in |tag`foo`|,
    // that might contain functions.
    if (!visit(tag)) {
      return false;
    }

    // The callsite object node is first.  This node only contains
    // internal strings or undefined and an array -- no user-controlled
    // expressions.
    CallSiteNode* element =
        &taggedTemplate->right()->as<ListNode>().head()->as<CallSiteNode>();
#ifdef DEBUG
    {
      ListNode* rawNodes = &element->head()->as<ListNode>();
      MOZ_ASSERT(rawNodes->isKind(ParseNodeKind::ArrayExpr));
      for (ParseNode* raw : rawNodes->contents()) {
        MOZ_ASSERT(raw->isKind(ParseNodeKind::TemplateStringExpr));
      }
      for (ParseNode* cooked : element->contentsFrom(rawNodes->pn_next)) {
        MOZ_ASSERT(cooked->isKind(ParseNodeKind::TemplateStringExpr) ||
                   cooked->isKind(ParseNodeKind::RawUndefinedExpr));
      }
    }
#endif

    // Next come any interpolated expressions in the tagged template.
    ParseNode* interpolated = element->pn_next;
    for (; interpolated; interpolated = interpolated->pn_next) {
      if (!visit(interpolated)) {
        return false;
      }
    }

    return true;
  }

 private:
  // Speed hack: this type of node can't contain functions, so skip walking it.
  [[nodiscard]] bool internalVisitSpecList(ListNode* pn) {
    // Import/export spec lists contain import/export specs containing only
    // pairs of names or strings. Alternatively, an export spec list may
    // contain a single export batch specifier.
#ifdef DEBUG
    bool isImport = pn->isKind(ParseNodeKind::ImportSpecList);
    ParseNode* item = pn->head();
    if (!isImport && item && item->isKind(ParseNodeKind::ExportBatchSpecStmt)) {
      MOZ_ASSERT(item->is<NullaryNode>());
    } else {
      for (ParseNode* item : pn->contents()) {
        if (item->is<UnaryNode>()) {
          auto* spec = &item->as<UnaryNode>();
          MOZ_ASSERT(spec->isKind(isImport
                                      ? ParseNodeKind::ImportNamespaceSpec
                                      : ParseNodeKind::ExportNamespaceSpec));
          MOZ_ASSERT(spec->kid()->isKind(ParseNodeKind::Name) ||
                     spec->kid()->isKind(ParseNodeKind::StringExpr));
        } else {
          auto* spec = &item->as<BinaryNode>();
          MOZ_ASSERT(spec->isKind(isImport ? ParseNodeKind::ImportSpec
                                           : ParseNodeKind::ExportSpec));
          MOZ_ASSERT(spec->left()->isKind(ParseNodeKind::Name) ||
                     spec->left()->isKind(ParseNodeKind::StringExpr));
          MOZ_ASSERT(spec->right()->isKind(ParseNodeKind::Name) ||
                     spec->right()->isKind(ParseNodeKind::StringExpr));
        }
      }
    }
#endif
    return true;
  }

 public:
  [[nodiscard]] bool visitImportSpecList(ListNode* pn) {
    return internalVisitSpecList(pn);
  }

  [[nodiscard]] bool visitExportSpecList(ListNode* pn) {
    return internalVisitSpecList(pn);
  }

  NameResolver(FrontendContext* fc, ParserAtomsTable& parserAtoms)
      : ParseNodeVisitor(fc),
        fc_(fc),
        parserAtoms_(parserAtoms),
        nparents_(0),
        buf_(fc) {}

  /*
   * Resolve names for all anonymous functions in the given ParseNode tree.
   */
  [[nodiscard]] bool visit(ParseNode* pn) {
    // Push pn to the parse node stack.
    if (nparents_ >= MaxParents) {
      // Silently skip very deeply nested functions.
      return true;
    }
    auto initialParents = nparents_;
    parents_[initialParents] = pn;
    nparents_++;

    bool ok = Base::visit(pn);

    // Pop pn from the parse node stack.
    nparents_--;
    MOZ_ASSERT(initialParents == nparents_, "nparents imbalance detected");
    MOZ_ASSERT(parents_[initialParents] == pn,
               "pushed child shouldn't change underneath us");
    AlwaysPoison(&parents_[initialParents], JS_OOB_PARSE_NODE_PATTERN,
                 sizeof(parents_[initialParents]), MemCheckKind::MakeUndefined);

    return ok;
  }
};

} /* anonymous namespace */

namespace {

// V8's names for functions that have none, which show in stack traces. While
// its parser reads something that a function can be assigned to it collects the
// names in that, and gives them to the functions on the right-hand side.
class ChromiumNameInferrer : public ParseNodeVisitor<ChromiumNameInferrer> {
  using Base = ParseNodeVisitor<ChromiumNameInferrer>;

  enum class NameType : uint8_t { Enclosing, Literal, Variable };
  struct Name {
    TaggedParserAtomIndex atom;
    NameType type;
    // An element whose key isn't a constant.
    bool isComputed;
  };
  struct Function {
    FunctionBox* funbox;
    // Whether its name comes from elsewhere, or is lost.
    bool isNamed;
  };

  ParserAtomsTable& parserAtoms_;
  const ChromiumSourceText& text_;
  const ChromiumNodePositions positions_;

  Vector<Name, 8, SystemAllocPolicy> names_;
  Vector<Function, 8, SystemAllocPolicy> functions_;
  size_t depth_ = 0;

  // The value of a property whose name is empty, which doesn't count as one.
  const ParseNode* unnamed_ = nullptr;

  // Functions that look as if they were called at once are compiled together
  // with the code that contains them. That loses their inferred names. The
  // first is one that follows a parenthesis or an exclamation mark.
  const ParseNode* likelyCalled_ = nullptr;
  const ParseNode* compiledAtOnce_ = nullptr;
  bool previousWasLikelyCalled_ = false;

  // Names that are collected in one of these are gone after it.
  class MOZ_RAII State {
    ChromiumNameInferrer* inferrer_;
    size_t length_;

   public:
    explicit State(ChromiumNameInferrer* inferrer)
        : inferrer_(inferrer), length_(inferrer->names_.length()) {
      inferrer->depth_++;
    }
    ~State() {
      inferrer_->names_.shrinkTo(length_);
      inferrer_->depth_--;
    }
  };

  [[nodiscard]] bool push(TaggedParserAtomIndex atom, NameType type,
                          bool isComputed = false) {
    if (!depth_ ||
        (type == NameType::Literal &&
         atom == TaggedParserAtomIndex::WellKnown::prototype())) {
      return true;
    }
    if (!names_.append(Name{atom, type, isComputed})) {
      ReportOutOfMemory(fc_);
      return false;
    }
    return true;
  }
  [[nodiscard]] bool pushLiteral(ParseNode* key) {
    return push(key->as<NameNode>().atom(), NameType::Literal);
  }

  static TaggedParserAtomIndex nameOf(const FunctionBox* funbox) {
    const TaggedParserAtomIndex name =
        funbox->hasGuessedAtom() ? TaggedParserAtomIndex::null()
                                 : funbox->displayAtom();
    return name == TaggedParserAtomIndex::WellKnown::empty()
               ? TaggedParserAtomIndex::null()
               : name;
  }

  // The name of a function that is a constructor, as its first letter says.
  [[nodiscard]] bool pushEnclosing(TaggedParserAtomIndex atom) {
    if (!atom) {
      return true;
    }
    UniqueChars chars = parserAtoms_.toNewUTF8CharsZ(fc_, atom);
    if (!chars) {
      return false;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(chars.get());
    char16_t first = bytes[0];
    if (first >= 0xE0 && first < 0xF0) {
      first = char16_t((first & 0xF) << 12 | (bytes[1] & 0x3F) << 6 |
                       (bytes[2] & 0x3F));
    } else if (first >= 0xC0) {
      first = char16_t((first & 0x1F) << 6 | (bytes[1] & 0x3F));
    }
    if (unicode::ToLowerCase(first) == first) {
      return true;
    }
    if (!names_.append(Name{atom, NameType::Enclosing, false})) {
      ReportOutOfMemory(fc_);
      return false;
    }
    return true;
  }

  [[nodiscard]] bool infer() {
    if (functions_.empty()) {
      return true;
    }
    StringBuilder buffer(fc_);
    bool isEmpty = true;
    for (size_t i = 0; i < names_.length(); i++) {
      const Name& name = names_[i];
      // Only the last one of several variables counts.
      if (name.type == NameType::Variable && i + 1 < names_.length() &&
          names_[i + 1].type == NameType::Variable) {
        continue;
      }
      if ((!isEmpty && !buffer.append('.')) ||
          !(name.isComputed ? buffer.append("<computed>")
                            : buffer.append(parserAtoms_, name.atom))) {
        return false;
      }
      isEmpty = false;
    }
    if (!isEmpty) {
      const TaggedParserAtomIndex atom =
          buffer.finishParserAtom(parserAtoms_, fc_);
      if (!atom) {
        return false;
      }
      for (const Function& function : functions_) {
        if (!function.isNamed && !function.funbox->hasGuessedAtom()) {
          function.funbox->setGuessedAtom(atom);
        }
      }
    }
    functions_.clear();
    return true;
  }
  void removeLast() {
    if (depth_ && !functions_.empty()) {
      functions_.popBack();
    }
  }
  [[nodiscard]] bool addFunction(FunctionBox* funbox, bool isNamed) {
    if (!depth_) {
      return true;
    }
    if (!functions_.append(Function{funbox, isNamed || nameOf(funbox)})) {
      ReportOutOfMemory(fc_);
      return false;
    }
    return true;
  }

  // The operand that |node| begins with, or nothing if a parenthesis does.
  static const ParseNode* firstOperand(const ParseNode* node) {
    while (true) {
      switch (node->getKind()) {
        case ParseNodeKind::CallExpr:
        case ParseNodeKind::OptionalCallExpr:
        case ParseNodeKind::TaggedTemplateExpr:
        case ParseNodeKind::DotExpr:
        case ParseNodeKind::ElemExpr:
        case ParseNodeKind::PrivateMemberExpr:
        case ParseNodeKind::OptionalDotExpr:
        case ParseNodeKind::OptionalElemExpr:
        case ParseNodeKind::OptionalPrivateMemberExpr:
          node = node->as<BinaryNode>().left();
          break;
        case ParseNodeKind::OptionalChain:
          node = node->as<UnaryNode>().kid();
          break;
        case ParseNodeKind::ConditionalExpr:
          node = node->as<TernaryNode>().kid1();
          break;
        case ParseNodeKind::CommaExpr:
        case ParseNodeKind::CoalesceExpr:
        case ParseNodeKind::OrExpr:
        case ParseNodeKind::AndExpr:
        case ParseNodeKind::AddExpr:
        case ParseNodeKind::StrictEqExpr:
        case ParseNodeKind::EqExpr:
        case ParseNodeKind::StrictNeExpr:
        case ParseNodeKind::NeExpr:
        case ParseNodeKind::InstanceOfExpr:
          node = node->as<ListNode>().head();
          break;
        default:
          return node;
      }
      if (node->isInParens()) {
        return nullptr;
      }
    }
  }
  static bool isFunctionExpression(const ParseNode* node, bool canBeAsync) {
    if (!node || !node->is<FunctionNode>()) {
      return false;
    }
    const FunctionNode& function = node->as<FunctionNode>();
    return function.syntaxKind() == FunctionSyntaxKind::Expression &&
           (canBeAsync || !function.funbox()->isAsync());
  }

  // Something that V8 parses as an assignment expression.
  [[nodiscard]] bool expression(ParseNode* node) {
    if (!node) {
      return true;
    }
    State state(this);
    return visit(node);
  }
  [[nodiscard]] bool expressions(ListNode* list) {
    for (ParseNode* item : list->contents()) {
      if (!expression(item->isKind(ParseNodeKind::Spread)
                          ? item->as<UnaryNode>().kid()
                          : item)) {
        return false;
      }
    }
    return true;
  }

  static bool isCall(ParseNode* node) {
    return node->is<CallNode>() &&
           !node->isKind(ParseNodeKind::OptionalCallExpr) &&
           !node->isKind(ParseNodeKind::TaggedTemplateExpr);
  }

  [[nodiscard]] bool visitMember(ParseNode* object, ParseNode* key) {
    if (!visit(object)) {
      return false;
    }
    // This engine makes object["key"] the same as object.key.
    return positions_.isFoldedKey(key->pn_pos.begin) ? pushKey(object, key)
                                                     : pushLiteral(key);
  }
  // A key in brackets counts except after a call.
  [[nodiscard]] bool pushKey(ParseNode* object, ParseNode* key) {
    if (ChromiumNodePositions::continuesCall(object)) {
      return true;
    }
    if (key->is<NameNode>() && !key->isKind(ParseNodeKind::Name)) {
      const TaggedParserAtomIndex atom = key->as<NameNode>().atom();
      const char32_t quote = text_.at(key->pn_pos.begin);
      uint32_t index;
      // Numbers that are no index have been made strings.
      if ((quote == '"' || quote == '\'' || quote == '`') &&
          !parserAtoms_.isIndex(atom, &index)) {
        return push(atom, NameType::Literal);
      }
    }
    return push(TaggedParserAtomIndex::null(), NameType::Literal, true);
  }
  [[nodiscard]] bool visitElement(ParseNode* object, ParseNode* key,
                                  bool isOptional) {
    if (!visit(object) || !expression(key)) {
      return false;
    }
    return isOptional || pushKey(object, key);
  }
  [[nodiscard]] bool visitArgumentList(ParseNode* arguments) {
    return expressions(&arguments->as<ListNode>());
  }
  [[nodiscard]] bool visitCall(CallNode* node) {
    if (node->left()->is<FunctionNode>() &&
        node->left()->as<FunctionNode>().syntaxKind() ==
            FunctionSyntaxKind::Arrow) {
      compiledAtOnce_ = node->left();
    }
    return visit(node->left()) && visitArgumentList(node->right());
  }
  [[nodiscard]] bool visitAssignment(AssignmentNode* node) {
    if (!visit(node->left()) || !expression(node->right())) {
      return false;
    }
    const bool isSimple = node->isKind(ParseNodeKind::AssignExpr) ||
                          node->isKind(ParseNodeKind::CoalesceAssignExpr) ||
                          node->isKind(ParseNodeKind::OrAssignExpr) ||
                          node->isKind(ParseNodeKind::AndAssignExpr);
    if (isSimple && !isCall(node->right())) {
      return infer();
    }
    removeLast();
    return true;
  }
  [[nodiscard]] bool visitDeclarations(ListNode* list) {
    for (ParseNode* item : list->contents()) {
      State state(this);
      if (!item->isKind(ParseNodeKind::AssignExpr)) {
        if (!visit(item)) {
          return false;
        }
        continue;
      }
      AssignmentNode* assignment = &item->as<AssignmentNode>();
      if (!visit(assignment->left()) || !expression(assignment->right())) {
        return false;
      }
      if (assignment->left()->isKind(ParseNodeKind::Name)) {
        if (isCall(assignment->right())) {
          removeLast();
        } else if (!infer()) {
          return false;
        }
      }
    }
    return true;
  }
  [[nodiscard]] bool visitProperty(ParseNode* key, ParseNode* value) {
    State state(this);
    if (key->isKind(ParseNodeKind::ComputedName)) {
      if (!expression(key->as<UnaryNode>().kid())) {
        return false;
      }
    } else if (key->is<NameNode>()) {
      if (!pushLiteral(key)) {
        return false;
      }
      if (key->as<NameNode>().atom() ==
          TaggedParserAtomIndex::WellKnown::empty()) {
        unnamed_ = value;
      }
    } else if (key->isKind(ParseNodeKind::NumberExpr)) {
      const TaggedParserAtomIndex atom =
          key->as<NumericLiteral>().toAtom(fc_, parserAtoms_);
      if (!atom || !push(atom, NameType::Literal)) {
        return false;
      }
    }
    return (!value || expression(value)) && infer();
  }

  // V8 has one function that initializes the fields of a class or runs its
  // static blocks, and one for each instance.
  [[nodiscard]] bool setInitializerName(FunctionNode* function, bool isStatic) {
    if (!function || function->funbox()->hasGuessedAtom()) {
      return true;
    }
    const char* name =
        isStatic ? "<static_initializer>" : "<instance_members_initializer>";
    const TaggedParserAtomIndex atom =
        parserAtoms_.internAscii(fc_, name, strlen(name));
    if (!atom) {
      return false;
    }
    function->funbox()->setGuessedAtom(atom);
    return true;
  }

  // Whether only the program can tell the name.
  bool isNamedLater(const ParseNode* node, const FunctionBox* funbox) const {
    return node->isDirectRHSAnonFunction() && !funbox->hasInferredName() &&
           node != unnamed_;
  }

  // The body of |node|, and what its parameters need.
  [[nodiscard]] bool visitBody(FunctionNode* node) {
    ParamsBodyNode* paramsBody = node->body();
    if (!paramsBody) {
      return true;
    }
    for (ParseNode* parameter : paramsBody->parameters()) {
      State state(this);
      if (parameter->isKind(ParseNodeKind::AssignExpr) &&
          node->syntaxKind() != FunctionSyntaxKind::Arrow) {
        AssignmentNode* assignment = &parameter->as<AssignmentNode>();
        if (!visit(assignment->left()) || !expression(assignment->right())) {
          return false;
        }
      } else if (!visit(parameter)) {
        return false;
      }
    }
    return visit(paramsBody->body());
  }
  // A function that is only parsed when it is called begins anew then.
  [[nodiscard]] bool visitLazyBody(FunctionNode* node) {
    if (!node->body()) {
      return true;
    }
    auto names = std::move(names_);
    auto functions = std::move(functions_);
    const size_t depth = depth_;
    names_.clear();
    functions_.clear();
    depth_ = 0;
    if (!pushEnclosing(nameOf(node->funbox())) || !visitBody(node)) {
      return false;
    }
    names_ = std::move(names);
    functions_ = std::move(functions);
    depth_ = depth;
    return true;
  }

 public:
  ChromiumNameInferrer(FrontendContext* fc, ParserAtomsTable& parserAtoms,
                       const ChromiumSourceText& text)
      : Base(fc), parserAtoms_(parserAtoms), text_(text), positions_(text) {}

  [[nodiscard]] bool run(ParseNode* root) {
    return root->is<FunctionNode>() ? visitLazyBody(&root->as<FunctionNode>())
                                    : visit(root);
  }

  [[nodiscard]] bool visit(ParseNode* node) {
    if (!node->isInParens()) {
      return Base::visit(node);
    }
    const ParseNode* first = firstOperand(node);
    if (isFunctionExpression(first, true)) {
      likelyCalled_ = first;
    } else if (first && first->is<FunctionNode>() &&
               first->as<FunctionNode>().syntaxKind() ==
                   FunctionSyntaxKind::Arrow &&
               !first->as<FunctionNode>().funbox()->isAsync()) {
      compiledAtOnce_ = first;
    }
    State state(this);
    return Base::visit(node);
  }

  [[nodiscard]] bool visitFunction(FunctionNode* node) {
    FunctionBox* funbox = node->funbox();
    const FunctionSyntaxKind kind = node->syntaxKind();
    if (kind == FunctionSyntaxKind::FieldInitializer ||
        kind == FunctionSyntaxKind::StaticClassBlock) {
      // Part of the class.
      return visitBody(node);
    }

    const bool isLikelyCalled = likelyCalled_ == node;
    const bool isCompiledAtOnce = isLikelyCalled || compiledAtOnce_ == node;
    likelyCalled_ = compiledAtOnce_ = nullptr;
    previousWasLikelyCalled_ = false;
    if (!(isCompiledAtOnce ? visitBody(node) : visitLazyBody(node))) {
      return false;
    }
    previousWasLikelyCalled_ = isLikelyCalled;
    if (kind != FunctionSyntaxKind::Arrow && funbox->explicitName()) {
      return true;
    }
    return addFunction(funbox, isCompiledAtOnce || isNamedLater(node, funbox));
  }

  [[nodiscard]] bool visitName(NameNode* node) {
    return push(node->atom(), NameType::Variable);
  }
  // These have names that no program can use.
  [[nodiscard]] bool visitThisExpr(UnaryNode* node) { return true; }
  [[nodiscard]] bool visitSuperBase(UnaryNode* node) { return true; }
  [[nodiscard]] bool visitNewTargetExpr(NewTargetNode* node) { return true; }
  [[nodiscard]] bool visitImportMetaExpr(BinaryNode* node) { return true; }
  [[nodiscard]] bool visitInitialYield(UnaryNode* node) { return true; }
  [[nodiscard]] bool visitSetThis(BinaryNode* node) {
    return visit(node->right());
  }

  [[nodiscard]] bool visitDotExpr(PropertyAccess* node) {
    return visitMember(node->left(), node->right());
  }
  [[nodiscard]] bool visitArgumentsLength(ArgumentsLength* node) {
    return visitMember(node->left(), node->right());
  }
  [[nodiscard]] bool visitOptionalDotExpr(OptionalPropertyAccess* node) {
    return visitMember(node->left(), node->right());
  }
  [[nodiscard]] bool visitPrivateMemberExpr(PrivateMemberAccess* node) {
    return visitMember(node->left(), node->right());
  }
  [[nodiscard]] bool visitOptionalPrivateMemberExpr(
      OptionalPrivateMemberAccess* node) {
    return visitMember(node->left(), node->right());
  }
  [[nodiscard]] bool visitElemExpr(PropertyByValue* node) {
    return visitElement(node->left(), node->right(), false);
  }
  [[nodiscard]] bool visitOptionalElemExpr(OptionalPropertyByValue* node) {
    return visitElement(node->left(), node->right(), true);
  }

  [[nodiscard]] bool visitCallExpr(CallNode* node) {
    if (!visitCall(node)) {
      return false;
    }
    removeLast();
    return true;
  }
  [[nodiscard]] bool visitOptionalCallExpr(CallNode* node) {
    return visitCallExpr(node);
  }
  [[nodiscard]] bool visitSuperCallExpr(CallNode* node) {
    return visitCallExpr(node);
  }
  [[nodiscard]] bool visitTaggedTemplateExpr(CallNode* node) {
    return visitCall(node);
  }
  [[nodiscard]] bool visitNewExpr(CallNode* node) {
    // This engine's parser marks a function after `new` like one that is in
    // parentheses.
    ParseNode* constructor = node->left();
    const uint32_t start = positions_.skipTrivia(node->pn_pos.begin + 3);
    const bool ok = constructor->is<FunctionNode>() && text_.at(start) != '('
                        ? Base::visit(constructor)
                        : visit(constructor);
    return ok && visitArgumentList(node->right());
  }
  [[nodiscard]] bool visitCallSiteObj(CallSiteNode* node) { return true; }
  [[nodiscard]] bool visitCallImportSpec(BinaryNode* node) {
    return expression(node->left()) && expression(node->right());
  }

#define VISIT_ASSIGNMENT(KIND)                           \
  [[nodiscard]] bool visit##KIND(AssignmentNode* node) { \
    return visitAssignment(node);                        \
  }
  VISIT_ASSIGNMENT(AssignExpr)
  VISIT_ASSIGNMENT(AddAssignExpr)
  VISIT_ASSIGNMENT(SubAssignExpr)
  VISIT_ASSIGNMENT(CoalesceAssignExpr)
  VISIT_ASSIGNMENT(OrAssignExpr)
  VISIT_ASSIGNMENT(AndAssignExpr)
  VISIT_ASSIGNMENT(BitOrAssignExpr)
  VISIT_ASSIGNMENT(BitXorAssignExpr)
  VISIT_ASSIGNMENT(BitAndAssignExpr)
  VISIT_ASSIGNMENT(LshAssignExpr)
  VISIT_ASSIGNMENT(RshAssignExpr)
  VISIT_ASSIGNMENT(UrshAssignExpr)
  VISIT_ASSIGNMENT(MulAssignExpr)
  VISIT_ASSIGNMENT(DivAssignExpr)
  VISIT_ASSIGNMENT(ModAssignExpr)
  VISIT_ASSIGNMENT(PowAssignExpr)
#undef VISIT_ASSIGNMENT
  // The initializer of a field, whose name has been seen.
  [[nodiscard]] bool visitInitExpr(BinaryNode* node) {
    return visit(node->right());
  }

  [[nodiscard]] bool visitNotExpr(UnaryNode* node) {
    if (!node->kid()->isInParens()) {
      const ParseNode* first = firstOperand(node->kid());
      if (isFunctionExpression(first, false)) {
        likelyCalled_ = first;
      }
    }
    return visit(node->kid());
  }
  [[nodiscard]] bool visitConditionalExpr(ConditionalExpression* node) {
    return visit(node->kid1()) && expression(node->kid2()) &&
           expression(node->kid3());
  }
  [[nodiscard]] bool visitCommaExpr(ListNode* node) {
    for (ParseNode* item : node->contents()) {
      if (item != node->head() && previousWasLikelyCalled_ &&
          !item->isInParens()) {
        const ParseNode* first = firstOperand(item);
        if (isFunctionExpression(first, false)) {
          likelyCalled_ = first;
        }
      }
      if (!expression(item)) {
        return false;
      }
    }
    return true;
  }
  [[nodiscard]] bool visitArrayExpr(ListNode* node) {
    return expressions(node);
  }
  [[nodiscard]] bool visitTemplateStringListExpr(ListNode* node) {
    return expressions(node);
  }
  [[nodiscard]] bool visitYieldExpr(UnaryNode* node) {
    return expression(node->kid());
  }
  [[nodiscard]] bool visitYieldStarExpr(UnaryNode* node) {
    return expression(node->kid());
  }
  [[nodiscard]] bool visitObjectExpr(ListNode* node) {
    for (ParseNode* member : node->contents()) {
      if (member->isKind(ParseNodeKind::Spread)) {
        if (!expression(member->as<UnaryNode>().kid())) {
          return false;
        }
      } else if (member->isKind(ParseNodeKind::MutateProto)) {
        State state(this);
        if (!push(TaggedParserAtomIndex::WellKnown::proto_(),
                  NameType::Literal) ||
            !expression(member->as<UnaryNode>().kid()) || !infer()) {
          return false;
        }
      } else if (!visitProperty(member->as<BinaryNode>().left(),
                                member->as<BinaryNode>().right())) {
        return false;
      }
    }
    return true;
  }

  [[nodiscard]] bool visitClassDecl(ClassNode* node) {
    if (!expression(node->heritage())) {
      return false;
    }
    FunctionBox* constructor = nullptr;
    for (ParseNode* member : node->memberList()->contents()) {
      if (member->isKind(ParseNodeKind::LexicalScope)) {
        member = member->as<LexicalScopeNode>().scopeBody();
      }
      if (member->is<StaticClassBlock>()) {
        FunctionNode* function = member->as<StaticClassBlock>().function();
        if (!visit(function) || !setInitializerName(function, true)) {
          return false;
        }
        continue;
      }
      ParseNode* value = member->as<BinaryNode>().right();
      if (member->is<ClassField>() &&
          !setInitializerName(member->as<ClassField>().initializer(),
                              member->as<ClassField>().isStatic())) {
        return false;
      }
      if (!value || !value->is<FunctionNode>() ||
          !value->as<FunctionNode>().funbox()->isClassConstructor()) {
        if (!visitProperty(member->as<BinaryNode>().left(), value)) {
          return false;
        }
        continue;
      }
      constructor = value->as<FunctionNode>().funbox();
      if (!visitLazyBody(&value->as<FunctionNode>())) {
        return false;
      }
      if (!member->isKind(ParseNodeKind::DefaultConstructor)) {
        State state(this);
        if (!push(TaggedParserAtomIndex::WellKnown::constructor(),
                  NameType::Literal) ||
            !infer()) {
          return false;
        }
      }
    }
    return !constructor ||
           addFunction(constructor, isNamedLater(node, constructor));
  }

  [[nodiscard]] bool visitVarStmt(DeclarationListNode* node) {
    return visitDeclarations(node);
  }
  [[nodiscard]] bool visitLetDecl(DeclarationListNode* node) {
    return visitDeclarations(node);
  }
  [[nodiscard]] bool visitConstDecl(DeclarationListNode* node) {
    return visitDeclarations(node);
  }
  [[nodiscard]] bool visitUsingDecl(DeclarationListNode* node) {
    return visitDeclarations(node);
  }
  [[nodiscard]] bool visitAwaitUsingDecl(DeclarationListNode* node) {
    return visitDeclarations(node);
  }

  [[nodiscard]] bool visitExpressionStmt(UnaryNode* node) {
    return expression(node->kid());
  }
  [[nodiscard]] bool visitReturnStmt(UnaryNode* node) {
    return expression(node->kid());
  }
  [[nodiscard]] bool visitThrowStmt(UnaryNode* node) {
    return expression(node->kid());
  }
  [[nodiscard]] bool visitIfStmt(TernaryNode* node) {
    return expression(node->kid1()) && visit(node->kid2()) &&
           (!node->kid3() || visit(node->kid3()));
  }
  [[nodiscard]] bool visitWhileStmt(BinaryNode* node) {
    return expression(node->left()) && visit(node->right());
  }
  [[nodiscard]] bool visitDoWhileStmt(BinaryNode* node) {
    return visit(node->left()) && expression(node->right());
  }
  [[nodiscard]] bool visitWithStmt(BinaryNode* node) {
    return expression(node->left()) && visit(node->right());
  }
  [[nodiscard]] bool visitForHead(TernaryNode* node) {
    return expression(node->kid1()) && expression(node->kid2()) &&
           expression(node->kid3());
  }
  [[nodiscard]] bool visitForIn(TernaryNode* node) {
    return expression(node->kid1()) && expression(node->kid3());
  }
  [[nodiscard]] bool visitForOf(TernaryNode* node) { return visitForIn(node); }
  [[nodiscard]] bool visitSwitchStmt(SwitchStatement* node) {
    return expression(&node->discriminant()) &&
           visit(&node->lexicalForCaseList());
  }
  [[nodiscard]] bool visitCase(CaseClause* node) {
    return expression(node->caseExpression()) && visit(node->statementList());
  }
  [[nodiscard]] bool visitCatch(BinaryNode* node) {
    return (!node->left() || node->left()->isKind(ParseNodeKind::Name) ||
            visit(node->left())) &&
           visit(node->right());
  }
};

}  // anonymous namespace

bool frontend::NameFunctions(FrontendContext* fc, ParserAtomsTable& parserAtoms,
                             ParseNode* pn) {
  NameResolver nr(fc, parserAtoms);
  return nr.visit(pn);
}

bool frontend::InferChromiumNames(FrontendContext* fc,
                                  ParserAtomsTable& parserAtoms,
                                  const ChromiumSourceText& text,
                                  ParseNode* pn) {
  ChromiumNameInferrer inferrer(fc, parserAtoms, text);
  return inferrer.run(pn);
}
