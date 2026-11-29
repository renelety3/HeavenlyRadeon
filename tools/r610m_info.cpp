// r610m_info — печать информации о Radeon 610M и статусе драйвера.
#include <cstdio>
#include <cstdint>

int main() {
    std::printf("HeavenlyRadeon — Radeon 610M (gfx1036)\n");
    std::printf("PCI: 1002:1681\n");
    std::printf("Backend: RADV (Mesa) over AMDRM kexts\n");
    std::printf("Translator: metal2vulkan (Metal AIR -> SPIR-V)\n");
    return 0;
}
