#pragma once
#include <cstdint>

namespace android_minimap {
// Observes only the retail minimap's own Canvas submissions, before GPU rendering.
class Scope {
public:
    Scope(uint32_t manager, uint32_t canvas);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
void Triangle(uint32_t batch, uint32_t a, uint32_t b, uint32_t c, uint32_t texture);
}
