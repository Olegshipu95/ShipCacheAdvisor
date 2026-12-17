#pragma once

#include "layout.h"
#include <llvm/Support/Error.h>

namespace ship {

llvm::Expected<Node> inspect(llvm::StringRef path, llvm::StringRef typeName);

} // namespace ship
