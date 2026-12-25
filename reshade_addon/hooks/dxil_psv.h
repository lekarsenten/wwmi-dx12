#pragma once
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

struct DxilSrvRegs {
    uint64_t lo = 0; // t0..t63 / t64..t127 bound in space 0 (SRV of any kind)
    uint64_t hi = 0;
    bool unbounded = false; // an SRV range with no upper bound (bindless): every register may be read
    uint8_t kind[128] = {}; // DXIL ResourceKind per register (0 = unknown / PSV0 v0)
    bool parsed = false; // a PSV0 part was found and read; false = fall back to the root signature
    bool has(unsigned r) const { return r < 64 ? ((lo >> r) & 1u) != 0 : (r < 128 && ((hi >> (r - 64)) & 1u) != 0); }
    // May this register be read at all: declared, or reachable through an unbounded range.
    bool reads(unsigned r) const { return !parsed || unbounded || has(r); }
};

bool DxilShaderSrvRegs(const void* code, size_t size, DxilSrvRegs& out);

// What a shader's container says about its interface: the PSV0 resource records by class, and the
// ISG1 / OSG1 signature elements as "<semantic><index>" ("TEXCOORD10", "SV_Position0").
struct DxilShape {
    unsigned samplers = 0;
    unsigned cbuffers = 0;
    unsigned typed_srvs = 0;
    unsigned other_resources = 0; // raw / structured SRVs and every UAV
    std::vector<std::string> inputs;
    std::vector<std::string> outputs;
};

// False unless the container carries PSV0, ISG1 and OSG1 and each parsed.
bool DxilShaderShape(const void* code, size_t size, DxilShape& out);

// One PSV0 resource record: PSVResourceType (1 sampler, 2 CBV, 3 typed / 4 raw / 5 structured SRV, 6..9 UAVs), its
// register space and range (upper 0xFFFFFFFF: unbounded), and the DXIL ResourceKind (0 in a PSV0 v0 record).
struct DxilBinding {
    uint32_t type = 0;
    uint32_t space = 0;
    uint32_t lower = 0;
    uint32_t upper = 0;
    uint32_t kind = 0;
};

// Every PSV0 resource record; false when the container has no PSV0 part or it does not parse.
bool DxilShaderBindings(const void* code, size_t size, std::vector<DxilBinding>& out);

// One ISG1 / OSG1 element: semantic name and index, the register and first component it is packed at, and the system
// value (0 = none).
struct DxilElement {
    std::string name;
    uint32_t index = 0;
    uint32_t reg = 0;
    uint32_t first = 0;
    uint32_t mask = 0;
    uint32_t system_value = 0;
    uint32_t component_type = 0; // 1 uint, 2 int, 3 float
};

// The input (ISG1) or output (OSG1) signature of a container; false when it has none or it does not parse.
bool DxilShaderInputs(const void* code, size_t size, std::vector<DxilElement>& out);
bool DxilShaderOutputs(const void* code, size_t size, std::vector<DxilElement>& out);
