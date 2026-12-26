/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*-
 * vim: set ts=8 sts=2 et sw=2 tw=80:
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef frontend_ChromiumPositions_h
#define frontend_ChromiumPositions_h

#include "mozilla/HashFunctions.h"

#include <stddef.h>
#include <stdint.h>

#include "js/AllocPolicy.h"
#include "js/HashTable.h"

namespace js {

class FrontendContext;

namespace frontend {

class ParseNode;

// Where V8 places the parts of a program. Its parser gives each node of the
// tree a position, and its bytecode generator each operation that can throw or
// run other code. The line and column numbers in a stack trace are those of the
// latter. In realms that present themselves as Chromium this engine's bytecode
// has the same ones.

// The program's text, by the offsets that parse nodes have.
class ChromiumSourceText {
 public:
  // The character at |offset|, and where the next one is. It is 0 where the
  // text ends.
  virtual char32_t at(uint32_t offset, uint32_t* next) const = 0;

  char32_t at(uint32_t offset) const {
    uint32_t next;
    return at(offset, &next);
  }
};

// The positions of nodes.
class ChromiumNodePositions {
  const ChromiumSourceText& text_;

 public:
  explicit ChromiumNodePositions(const ChromiumSourceText& text)
      : text_(text) {}

  // Whether a constant key was written like this one: object["key"].
  bool isFoldedKey(uint32_t offset) const;

  // Whether |object| is a call, or a member of what a call returned: V8 parses
  // the rest of such a chain in a function of its own.
  static bool continuesCall(const ParseNode* object);

  // Where the token at or after |offset| is.
  uint32_t skipTrivia(uint32_t offset) const;

  // The token after |node| and the parentheses around it, whose number can be
  // wanted.
  uint32_t tokenAfter(const ParseNode* node, uint32_t* parentheses = nullptr) const;

  // The start of |node|. That of a function's node is not always its text's.
  static uint32_t begin(const ParseNode* node);

  // The first token of |node|, which can be a parenthesis. Something else must
  // follow it than one of another expression.
  uint32_t start(const ParseNode* node) const;

  // The last token of something that is declared or updated.
  static uint32_t lastToken(const ParseNode* node);

  // The initializer of `pattern = initializer` in a declaration.
  uint32_t ofInitializer(const ParseNode* declarator) const;

  // The first expression in the head of a `for` statement.
  uint32_t ofLoopHead(const ParseNode* loop) const;

  // V8's position of |node|.
  uint32_t of(const ParseNode* node) const;
};

// The positions of what a function or a program does.
class ChromiumPositions {
 public:
  enum class Role : uint8_t {
    // What the operation says.
    FromOperation,

    // Reading a property or a variable. A variable that is called but is a
    // property of the global object has another position.
    Load,
    LoadGlobal,
    // Writing to it, or the check that a declared name can be written.
    Store,
    // Any other operation of a node. That of a list of operands is Combine, for
    // each operand but the first, or a template's.
    Operate,
    Combine,
    Call,
    // The protocol of iterators: getting one and its method, calling that, and
    // `return`.
    Iterate,
    Next,
    Close,
    // The conversion of a computed key.
    Key,
    // Checking that a pattern can be applied to a value.
    Coerce,
    Suspend,
    // The end of a class definition, and the initializers of its fields.
    Define,
    Fields,
    // Getting the constructor for `super()`.
    Super,
    // Any use of a private name that is one of a method.
    Brand,
  };

  // V8 gives optional chains no position, and then has that of the start of the
  // script.
  static constexpr uint32_t ScriptStart = 0;

  // Go through |root|, a function or the body of a program that begins at
  // |begin|. Returns false if there is no memory, or if it is too deep.
  [[nodiscard]] bool compute(FrontendContext* fc,
                             const ChromiumSourceText& text, ParseNode* root,
                             uint32_t begin, bool isStrict);

  // Returns whether V8 has this operation.
  bool lookup(const ParseNode* node, Role role, uint32_t* position) const {
    auto entry = positions_.lookup(Key{node, role});
    if (!entry) {
      return false;
    }
    *position = entry->value();
    return true;
  }

 private:
  struct Key {
    const ParseNode* node;
    Role role;

    using Lookup = Key;
    static mozilla::HashNumber hash(const Lookup& key) {
      return mozilla::HashGeneric(key.node, uint32_t(key.role));
    }
    static bool match(const Key& a, const Lookup& b) {
      return a.node == b.node && a.role == b.role;
    }
  };

  friend class ChromiumPositionGenerator;
  js::HashMap<Key, uint32_t, Key, js::SystemAllocPolicy> positions_;
};

} /* namespace frontend */
} /* namespace js */

#endif /* frontend_ChromiumPositions_h */
