#pragma once

#include "backend.hpp"

namespace l4{

    struct RuntimeBackendSnapshot{
        std::uint64_t version;
        std::vector<std::shared_ptr<Backend>> backends;
    };

}
