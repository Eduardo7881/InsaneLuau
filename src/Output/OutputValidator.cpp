#include "InsaneLuau/Decompiler.hpp"
#include "InsaneLuau/Diagnostics.hpp"

#if defined(INSANELUAU_WITH_LUAU_VALIDATION)

#include "Luau/Allocator.h"
#include "Luau/Ast.h"
#include "Luau/ParseOptions.h"
#include "Luau/ParseResult.h"
#include "Luau/Parser.h"

namespace insaneluau {
namespace output {

bool validateLuauSource(const std::string& source, Diagnostics& diagnostics) {
    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    Luau::ParseOptions options;
    options.captureComments = false;
    options.allowDeclarationSyntax = false;

    Luau::ParseResult result = Luau::Parser::parse(
        source.data(), source.size(), names, allocator, options);

    if (!result.errors.empty()) {
        for (const auto& e : result.errors) {
            diagnostics.error("IL6001",
                std::string("Generated source failed Luau parse: ") +
                e.getMessage());
        }
        return false;
    }
    return true;
}

} // namespace output
} // namespace insaneluau

#else

namespace insaneluau {
namespace output {

bool validateLuauSource(const std::string&, Diagnostics& diagnostics) {
    diagnostics.error(
        "IL6000",
        "Luau parser validation is unavailable in this build; configure with "
        "INSANELUAU_WITH_LUAU_VALIDATION=ON");
    return false;
}

} // namespace output
} // namespace insaneluau

#endif
