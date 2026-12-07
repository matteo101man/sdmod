#pragma once
#include <cstddef>

namespace sdmod
{
    struct SpawnMenuCategory
    {
        const char* name;
        const char* (*label)(size_t);
        void (*spawn)(size_t);
    };

    bool EnsureMenuRenderer();
    void SpawnMenuFrame(const SpawnMenuCategory* categories, size_t count, bool inWorld);
}
