#include "ux/core/exit.hpp"

namespace ux::core {

int map_exec_error(std::uint32_t win32_err) noexcept {
    switch (win32_err) {
        case kErrSuccess:
            return 0;
        case kErrAccessDenied:
        case kErrSharingViolation:
            return 126;
        case kErrFileNotFound:
        case kErrPathNotFound:
        case kErrModNotFound:
            return 127;
        case kErrInvalidParameter:
        case kErrBadArguments:
            return 2;
        case kErrOperationAborted:
            return 130;
        default:
            return 1;
    }
}

int map_operand_error(std::uint32_t win32_err) noexcept {
    switch (win32_err) {
        case kErrSuccess:
            return 0;
        case kErrInvalidParameter:
        case kErrBadArguments:
            return 2;
        case kErrOperationAborted:
            return 130;
        case kErrFileNotFound:
        case kErrPathNotFound:
        case kErrAccessDenied:
        case kErrSharingViolation:
        default:
            return 1;
    }
}

} // namespace ux::core
