/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef frontend_NameFunctions_h
#define frontend_NameFunctions_h

#include "js/TypeDecls.h"

namespace js {

class FrontendContext;

namespace frontend {

class ChromiumSourceText;
class ParseNode;
class ParserAtomsTable;

[[nodiscard]] bool NameFunctions(FrontendContext* fc,
                                 ParserAtomsTable& parserAtoms, ParseNode* pn);

// The same as V8 does it.
[[nodiscard]] bool InferChromiumNames(FrontendContext* fc,
                                      ParserAtomsTable& parserAtoms,
                                      const ChromiumSourceText& text,
                                      ParseNode* pn);

} /* namespace frontend */
} /* namespace js */

#endif /* frontend_NameFunctions_h */
