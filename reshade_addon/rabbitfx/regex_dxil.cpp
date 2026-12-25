// regex_dxil.cpp -- OURS. See regex_dxil.h.
#include "regex_dxil.h"

#include "dxil_text.h"
#include "../migoto/dx11_text.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <utility>

namespace {

using namespace DxilText;

const char kTex1dType[] = "%\"class.Texture1D<vector<float, 4> >\"";
const char kTex1dMips[] = "%\"class.Texture1D<vector<float, 4> >::mips_type\"";
const char kTex1dDcl[] = "dcl_resource_texture1d (float,float,float,float) t";
const char kLdTex1d[] = "ld_indexable(texture1d)(float,float,float,float)";

int CompIndex(char c)
{
    switch (c) {
    case 'x': return 0;
    case 'y': return 1;
    case 'z': return 2;
    case 'w': return 3;
    default: return -1;
    }
}

struct Operand {
    char kind = 0; // 'r', 'o', 't', 'l'
    unsigned reg = 0;
    std::string comps; // the mask or swizzle as written; empty: none
    std::vector<std::string> lits; // 'l': the components as written
};

bool ParseOperand(const std::string& text, Operand& op, std::string& why)
{
    op = Operand();
    if (text.empty() || text[0] == '-' || text[0] == '|') {
        why = "the operand modifier in `" + text + "` is not translated";
        return false;
    }
    if (text.compare(0, 2, "l(") == 0) {
        const size_t close = text.find(')');
        if (close == std::string::npos || close + 1 != text.size()) {
            why = "the literal `" + text + "` did not parse";
            return false;
        }
        op.kind = 'l';
        op.lits = Dx11Operands(text.substr(2, close - 2));
        if (op.lits.empty() || op.lits.size() > 4) {
            why = "the literal `" + text + "` did not parse";
            return false;
        }
        return true;
    }
    const char k = text[0];
    if (k != 'r' && k != 'o' && k != 't') {
        why = "the operand `" + text + "` is not translated";
        return false;
    }
    char* end = nullptr;
    const unsigned long reg = std::strtoul(text.c_str() + 1, &end, 10);
    if (end == text.c_str() + 1) {
        why = "the operand `" + text + "` is not translated";
        return false;
    }
    op.kind = k;
    op.reg = (unsigned)reg;
    if (*end == '.') {
        op.comps = end + 1;
        for (const char c : op.comps)
            if (CompIndex(c) < 0) {
                why = "the operand `" + text + "` did not parse";
                return false;
            }
    } else if (*end) {
        why = "the operand `" + text + "` is not translated";
        return false;
    }
    return true;
}

// The source component a destination component `c` reads, by DX11's rules: one letter replicates, four index by
// component, otherwise the letters follow the mask's components in order.
int Pick(const std::string& swz, const std::string& mask, int c)
{
    if (swz.empty()) return c;
    if (swz.size() == 1) return CompIndex(swz[0]);
    if (swz.size() == 4) return CompIndex(swz[c]);
    const size_t pos = mask.find("xyzw"[c]);
    return pos < swz.size() ? CompIndex(swz[pos]) : -1;
}

// A literal component's 32 bits: with a '.' or an exponent it is a float, otherwise an integer.
bool LitBits(const std::string& s, uint32_t& bits)
{
    char* end = nullptr;
    if (s.find_first_of(".eE") != std::string::npos && s.compare(0, 2, "0x") != 0) {
        const float f = std::strtof(s.c_str(), &end);
        std::memcpy(&bits, &f, sizeof bits);
    } else {
        bits = (uint32_t)std::strtoll(s.c_str(), &end, 0);
    }
    return end && *end == '\0';
}

struct Srv {
    unsigned reg = 0; // placed: the register the shader reads it at
    long long id = 0;
    std::string handle;
};

// A space-0 SRV range the shader itself declares.
struct GameSrvRange {
    long long id = 0;
    long long lower = 0;
    long long range = 0;
    bool unbounded = false;

    bool Covers(unsigned reg) const { return lower <= (long long)reg && (unbounded || lower + range > (long long)reg); }
    std::string Name() const
    {
        return "the shader declares t" + std::to_string(lower) +
            (unbounded ? " unbounded" : " x" + std::to_string(range));
    }
};

struct OutputElement {
    long long id = -1;
    long long start_col = 0;
    long long cols = 0;
};

using Lane = std::pair<unsigned, int>; // r<n>, component

// One insertion site: the insert's instructions as LLVM IR text, values named %<prefix>_<n>.
class Emitter {
public:
    Emitter(const std::string& prefix, const RegexInsert& ins, const std::map<unsigned, Srv>& srvs,
        const std::vector<GameSrvRange>& game_srvs, const std::map<unsigned, OutputElement>& outputs)
        : prefix_(prefix),
          ins_(ins),
          srvs_(srvs),
          game_srvs_(game_srvs),
          outputs_(outputs)
    {}

    bool Run(std::string& ir, std::string& why)
    {
        for (const std::string& line : ins_.code)
            if (!Instruction(Dx11Trim(line), why)) return false;
        if (!open_.empty()) {
            why = "if_nz without endif";
            return false;
        }
        ir = text_;
        return true;
    }

private:
    std::string Fresh() { return "%" + prefix_ + "_" + std::to_string(next_++); }
    void Emit(const std::string& line) { text_ += "  " + line + "\n"; }

    bool Instruction(const std::string& line, std::string& why)
    {
        const size_t sp = line.find(' ');
        const std::string opcode = line.substr(0, sp);
        const std::vector<std::string> args =
            sp == std::string::npos ? std::vector<std::string>() : Dx11Operands(line.substr(sp + 1));
        std::vector<Operand> ops(args.size());
        for (size_t i = 0; i < args.size(); ++i)
            if (!ParseOperand(args[i], ops[i], why)) {
                why += " (in `" + line + "`)";
                return false;
            }
        if (opcode == "mov" && ops.size() == 2) return Mov(ops[0], ops[1], line, why);
        if (opcode == "eq" && ops.size() == 3) return Eq(ops[0], ops[1], ops[2], line, why);
        if (opcode == "if_nz" && ops.size() == 1) return IfNz(ops[0], line, why);
        if (opcode == "endif" && ops.empty()) return EndIf(why);
        if (opcode == kLdTex1d && ops.size() == 3) return Ld(ops[0], ops[1], ops[2], line, why);
        why = opcode + " is not translated (`" + line + "`)";
        return false;
    }

    bool LaneI(
        const Operand& op, const std::string& mask, int c, const std::string& line, std::string& v, std::string& why)
    {
        if (op.kind == 'l') {
            const size_t n = op.lits.size();
            const size_t pos = n == 1 ? 0 : n == 4 ? (size_t)c : mask.find("xyzw"[c]);
            uint32_t bits = 0;
            if (pos >= n || !LitBits(op.lits[pos], bits)) {
                why = "the literal in `" + line + "` did not parse";
                return false;
            }
            v = std::to_string((int32_t)bits);
            return true;
        }
        if (op.kind != 'r') {
            why = "reading " + std::string(1, op.kind) + std::to_string(op.reg) + " is not translated (`" + line + "`)";
            return false;
        }
        const int s = Pick(op.comps, mask, c);
        if (op.reg < ins_.view_temps) {
            why = "`" + line + "` reads the game's r" + std::to_string(op.reg);
            return false;
        }
        const Lane lane{ op.reg, s };
        if (poisoned_.count(lane)) {
            why = "temp written in a branch is read after it (`" + line + "`)";
            return false;
        }
        const auto it = lanes_.find(lane);
        if (s < 0 || it == lanes_.end()) {
            why = "`" + line + "` reads a temp the insert never wrote";
            return false;
        }
        v = it->second;
        return true;
    }

    bool LaneF(
        const Operand& op, const std::string& mask, int c, const std::string& line, std::string& v, std::string& why)
    {
        std::string i;
        if (!LaneI(op, mask, c, line, i, why)) return false;
        if (op.kind == 'l') {
            const int32_t bits = (int32_t)std::strtol(i.c_str(), nullptr, 10);
            float f = 0.f;
            std::memcpy(&f, &bits, sizeof f);
            v = FloatLit(f);
            return true;
        }
        v = Fresh();
        Emit(v + " = bitcast i32 " + i + " to float");
        return true;
    }

    bool Store(const Operand& dst, int c, const std::string& v, const std::string& line, std::string& why)
    {
        if (dst.kind == 'r') {
            const Lane lane{ dst.reg, c };
            lanes_[lane] = v;
            poisoned_.erase(lane);
            if (!open_.empty()) open_.back().written.insert(lane);
            return true;
        }
        if (dst.kind == 'o') {
            const auto it = outputs_.find(dst.reg);
            if (it == outputs_.end()) {
                why = "o" + std::to_string(dst.reg) + " is not a float SV_Target of the shader (`" + line + "`)";
                return false;
            }
            const long long col = c - it->second.start_col;
            if (col < 0 || col >= it->second.cols) {
                why = "o" + std::to_string(dst.reg) + "." + "xyzw"[c] + " is outside its signature element (`" + line +
                    "`)";
                return false;
            }
            const std::string f = Fresh();
            Emit(f + " = bitcast i32 " + v + " to float");
            Emit("call void @dx.op.storeOutput.f32(i32 5, i32 " + std::to_string(it->second.id) + ", i32 0, i8 " +
                std::to_string(col) + ", float " + f + ")");
            return true;
        }
        why = "writing " + std::string(1, dst.kind) + std::to_string(dst.reg) + " is not translated (`" + line + "`)";
        return false;
    }

    // DX11 reads every source before it writes: the values are all read by now.
    bool StoreAll(const Operand& dst, const std::vector<std::pair<int, std::string>>& values, const std::string& line,
        std::string& why)
    {
        for (const auto& [c, v] : values)
            if (!Store(dst, c, v, line, why)) return false;
        return true;
    }

    bool Dest(const Operand& dst, const std::string& line, std::string& why)
    {
        if ((dst.kind != 'r' && dst.kind != 'o') || dst.comps.empty()) {
            why = "the destination of `" + line + "` is not translated";
            return false;
        }
        return true;
    }

    bool Mov(const Operand& d, const Operand& s, const std::string& line, std::string& why)
    {
        if (!Dest(d, line, why)) return false;
        std::vector<std::pair<int, std::string>> values;
        for (const char m : d.comps) {
            const int c = CompIndex(m);
            std::string v;
            if (!LaneI(s, d.comps, c, line, v, why)) return false;
            values.emplace_back(c, v);
        }
        return StoreAll(d, values, line, why);
    }

    bool Eq(const Operand& d, const Operand& a, const Operand& b, const std::string& line, std::string& why)
    {
        if (!Dest(d, line, why)) return false;
        std::vector<std::pair<int, std::string>> values;
        for (const char m : d.comps) {
            const int c = CompIndex(m);
            std::string fa;
            std::string fb;
            if (!LaneF(a, d.comps, c, line, fa, why) || !LaneF(b, d.comps, c, line, fb, why)) return false;
            const std::string cmp = Fresh();
            const std::string v = Fresh();
            Emit(cmp + " = fcmp oeq float " + fa + ", " + fb);
            Emit(v + " = select i1 " + cmp + ", i32 -1, i32 0");
            values.emplace_back(c, v);
        }
        return StoreAll(d, values, line, why);
    }

    bool IfNz(const Operand& s, const std::string& line, std::string& why)
    {
        if (ins_.at == RegexInsertAt::Entry) {
            why = "if_nz at the shader's entry is not translated (`" + line + "`)";
            return false;
        }
        if (s.kind != 'r' || s.comps.size() != 1) {
            why = "the condition of `" + line + "` is not one temp component";
            return false;
        }
        std::string v;
        if (!LaneI(s, s.comps, CompIndex(s.comps[0]), line, v, why)) return false;
        const std::string cond = Fresh();
        Branch b;
        b.then = prefix_ + "_then" + std::to_string(next_);
        b.join = prefix_ + "_join" + std::to_string(next_++);
        Emit(cond + " = icmp ne i32 " + v + ", 0");
        Emit("br i1 " + cond + ", label %" + b.then + ", label %" + b.join);
        text_ += "\n" + b.then + ":\n";
        open_.push_back(b);
        return true;
    }

    bool EndIf(std::string& why)
    {
        if (open_.empty()) {
            why = "endif without if_nz";
            return false;
        }
        const Branch b = open_.back();
        open_.pop_back();
        Emit("br label %" + b.join);
        text_ += "\n" + b.join + ":\n";
        for (const Lane& lane : b.written) {
            poisoned_.insert(lane);
            if (!open_.empty()) open_.back().written.insert(lane);
        }
        return true;
    }

    bool Ld(const Operand& d, const Operand& addr, const Operand& res, const std::string& line, std::string& why)
    {
        if (d.kind != 'r' || d.comps.empty()) {
            why = "the destination of `" + line + "` is not a temp";
            return false;
        }
        const auto srv = res.kind == 't' ? srvs_.find(res.reg) : srvs_.end();
        if (srv == srvs_.end()) {
            for (const GameSrvRange& g : game_srvs_)
                if (res.kind == 't' && g.Covers(res.reg)) {
                    why = "t" + std::to_string(res.reg) + " is the game's (" + g.Name() +
                        "), reading it is not translated (`" + line + "`)";
                    return false;
                }
            why = "`" + line + "` loads a texture the insert does not declare";
            return false;
        }
        uint32_t x = 0;
        uint32_t mip = 0;
        if (addr.kind != 'l' || !LitBits(addr.lits[0], x) || (addr.lits.size() == 4 && !LitBits(addr.lits[3], mip))) {
            why = "the address of `" + line + "` is not an integer literal";
            return false;
        }
        const std::string ld = Fresh();
        Emit(ld + " = call %dx.types.ResRet.f32 @dx.op.textureLoad.f32(i32 66, %dx.types.Handle " + srv->second.handle +
            ", i32 " + std::to_string((int32_t)mip) + ", i32 " + std::to_string((int32_t)x) +
            ", i32 undef, i32 undef, i32 undef, i32 undef, i32 undef)");
        for (const char m : d.comps) {
            const int c = CompIndex(m);
            const int s = Pick(res.comps, d.comps, c);
            if (s < 0) {
                why = "the swizzle of `" + line + "` did not parse";
                return false;
            }
            const std::string e = Fresh();
            const std::string v = Fresh();
            Emit(e + " = extractvalue %dx.types.ResRet.f32 " + ld + ", " + std::to_string(s));
            Emit(v + " = bitcast float " + e + " to i32");
            if (!Store(d, c, v, line, why)) return false;
        }
        return true;
    }

    struct Branch {
        std::string then;
        std::string join;
        std::set<Lane> written;
    };

    std::string prefix_;
    const RegexInsert& ins_;
    const std::map<unsigned, Srv>& srvs_;
    const std::vector<GameSrvRange>& game_srvs_;
    const std::map<unsigned, OutputElement>& outputs_;
    unsigned next_ = 0;
    std::string text_;
    std::map<Lane, std::string> lanes_;
    std::set<Lane> poisoned_;
    std::vector<Branch> open_;
};

// A name for the handle of t<reg> that the module does not define: an earlier insert's handle keeps its name.
std::string FreshHandle(const Module& m, unsigned reg)
{
    const std::string base = "%rgx_t" + std::to_string(reg);
    std::string name = base;
    for (unsigned k = 1; m.t.find("\n  " + name + " = ") != std::string::npos; ++k)
        name = base + "_" + std::to_string(k);
    return name;
}

// Whether an instruction of `ins` names t<reg>.
bool ReadsTexture(const RegexInsert& ins, unsigned reg)
{
    const std::string name = "t" + std::to_string(reg);
    for (const std::string& line : ins.code)
        for (size_t at = line.find(name); at != std::string::npos; at = line.find(name, at + 1)) {
            const size_t end = at + name.size();
            if ((at == 0 || !(isalnum((unsigned char)line[at - 1]) || line[at - 1] == '_')) &&
                (end == line.size() || !isalnum((unsigned char)line[end])))
                return true;
        }
    return false;
}

// The edit of the module text; `out.why` says what failed.
bool Translate(Module& m, const RegexInsert& ins, const std::vector<RegexDxilSrv>& earlier, RegexDxilResult& out)
{
    std::string& why = out.why;
    m.Scan();
    const size_t ep = m.t.find("\n!dx.entryPoints = !{!");
    if (ep == std::string::npos) {
        why = "no !dx.entryPoints";
        return false;
    }
    const int ep_node = atoi(m.t.c_str() + ep + 22);
    auto eops = Operands(m.Node(ep_node));
    const size_t at = eops.size() < 5 ? std::string::npos : eops[0].find('@');
    if (at == std::string::npos) {
        why = "the entry point names no function";
        return false;
    }
    const std::string fn = eops[0].substr(at);
    const auto sigs = Operands(m.Node(NodeRef(eops[2])));

    std::map<unsigned, OutputElement> outputs;
    if (sigs.size() > 1 && NodeRef(sigs[1]) >= 0)
        for (const auto& el_ref : Operands(m.Node(NodeRef(sigs[1])))) {
            const auto f = Operands(m.Node(NodeRef(el_ref)));
            if (f.size() < 11 || f[1] != "!\"SV_Target\"" || f[2] != "i8 9") continue;
            const auto idx = Operands(m.Node(NodeRef(f[4])));
            long long index = 0;
            OutputElement e;
            if (idx.empty() || !IntOf(idx[0], index) || !IntOf(f[0], e.id) || !IntOf(f[7], e.cols) ||
                !IntOf(f[9], e.start_col))
                continue;
            outputs[(unsigned)index] = e;
        }

    std::vector<unsigned> regs;
    for (const std::string& d : ins.decls) {
        const std::string t = Dx11Trim(d);
        char* end = nullptr;
        const unsigned long reg = t.compare(0, std::strlen(kTex1dDcl), kTex1dDcl) == 0
            ? std::strtoul(t.c_str() + std::strlen(kTex1dDcl), &end, 10)
            : 0;
        if (!end || *end || end == t.c_str() + std::strlen(kTex1dDcl)) {
            why = "the declaration `" + t + "` is not translated";
            return false;
        }
        regs.push_back((unsigned)reg);
    }

    int res_node = NodeRef(eops[3]);
    std::vector<std::string> rops =
        res_node >= 0 ? Operands(m.Node(res_node)) : std::vector<std::string>{ "null", "null", "null", "null" };
    if (rops.size() != 4) {
        why = "the resource node has " + std::to_string(rops.size()) + " operands";
        return false;
    }
    const int srv_list_node = NodeRef(rops[0]);
    std::vector<std::string> srv_list;
    if (srv_list_node >= 0) srv_list = Operands(m.Node(srv_list_node));
    long long next_id = 0;
    std::vector<GameSrvRange> game_srvs;
    for (const auto& rec_ref : srv_list) {
        const auto f = Operands(m.Node(NodeRef(rec_ref)));
        long long id = 0;
        long long space = 0;
        long long lower = 0;
        long long range = 0;
        if (f.size() < 7 || !IntOf(f[0], id) || !IntOf(f[3], space) || !IntOf(f[4], lower) || !IntOf(f[5], range)) {
            why = "SRV record " + rec_ref + " did not parse";
            return false;
        }
        if (id >= next_id) next_id = id + 1;
        if (space != 0) continue;
        GameSrvRange g;
        g.id = id;
        g.lower = lower;
        g.range = range;
        g.unbounded = range < 0 || range >= 0xFFFFFFFFll;
        for (const unsigned r : regs)
            if (g.Covers(r)) {
                why = "t" + std::to_string(r) + " is the game's (" + g.Name() + ")";
                return false;
            }
        game_srvs.push_back(g);
    }
    if (!regs.empty() && m.t.find("@dx.op.createHandleFromBinding(") != std::string::npos) {
        why = "the shader binds resources with createHandleFromBinding (SM 6.6), not translated";
        return false;
    }

    long long next_reg = 0;
    for (const GameSrvRange& g : game_srvs) {
        if (g.unbounded && !regs.empty()) {
            why = "no register after the shader's own for t" + std::to_string(regs[0]) + " (" + g.Name() + ")";
            return false;
        }
        if (g.lower + g.range > next_reg) next_reg = g.lower + g.range;
    }
    std::map<unsigned, Srv> srvs;
    if (!regs.empty()) {
        const int tag = m.AddNode("!{i32 0, i32 9}");
        for (const unsigned r : regs) {
            Srv s;
            s.reg = (unsigned)next_reg++;
            s.id = next_id++;
            s.handle = FreshHandle(m, r);
            const int rec =
                m.AddNode("!{i32 " + std::to_string(s.id) + ", " + kTex1dType + "* undef, !\"\", i32 0, i32 " +
                    std::to_string(s.reg) + ", i32 1, i32 1, i32 0, !" + std::to_string(tag) + "}");
            srv_list.push_back("!" + std::to_string(rec));
            srvs[r] = s;
            out.srvs.push_back({ r, s.reg });
        }
        if (srv_list_node >= 0) {
            m.SetNode(srv_list_node, "!" + std::to_string(srv_list_node) + " = " + Join(srv_list));
        } else {
            rops[0] = "!" + std::to_string(m.AddNode(Join(srv_list)));
            if (res_node >= 0) {
                m.SetNode(res_node, "!" + std::to_string(res_node) + " = " + Join(rops));
            } else {
                res_node = m.AddNode(Join(rops));
                eops[3] = "!" + std::to_string(res_node);
                m.SetNode(ep_node, "!" + std::to_string(ep_node) + " = " + Join(eops));
                if (m.t.find("\n!dx.resources = ") == std::string::npos)
                    m.t.insert(ep + 1, "!dx.resources = !{!" + std::to_string(res_node) + "}\n");
            }
        }
    }
    for (const RegexDxilSrv& e : earlier) {
        if (srvs.count(e.declared) || !ReadsTexture(ins, e.declared)) continue;
        const auto g = std::find_if(game_srvs.begin(), game_srvs.end(),
            [&](const GameSrvRange& r) { return !r.unbounded && r.lower == (long long)e.placed && r.range == 1; });
        if (g == game_srvs.end()) {
            why = "t" + std::to_string(e.declared) + ", placed at t" + std::to_string(e.placed) +
                " by an earlier insert, is not among the shader's SRVs";
            return false;
        }
        Srv s;
        s.reg = e.placed;
        s.id = g->id;
        s.handle = FreshHandle(m, e.declared);
        srvs[e.declared] = s;
    }

    const size_t def = m.t.find("\ndefine void " + fn + "(");
    const size_t brace = def == std::string::npos ? def : m.t.find("{\n", def);
    const size_t end = brace == std::string::npos ? brace : m.t.find("\n}\n", brace);
    if (end == std::string::npos) {
        why = "no body for " + fn;
        return false;
    }
    std::vector<size_t> rets;
    for (size_t r = m.t.find("\n  ret void", brace); r != std::string::npos && r < end;
        r = m.t.find("\n  ret void", r + 1))
        rets.push_back(r + 1);
    if (rets.empty()) {
        why = "no `ret void` in " + fn;
        return false;
    }
    std::vector<size_t> sites;
    if (ins.at == RegexInsertAt::Entry)
        sites.push_back(brace + 2);
    else
        sites = rets;
    unsigned chain = 0;
    while (m.t.find("rgx" + std::to_string(chain) + "s") != std::string::npos) ++chain;
    for (size_t i = sites.size(); i-- > 0;) {
        Emitter e("rgx" + std::to_string(chain) + "s" + std::to_string(i), ins, srvs, game_srvs, outputs);
        std::string ir;
        if (!e.Run(ir, why)) return false;
        m.t.insert(sites[i], ir);
    }
    std::string handles;
    for (const auto& [r, s] : srvs)
        handles += "  " + s.handle + " = call %dx.types.Handle @dx.op.createHandle(i32 57, i8 0, i32 " +
            std::to_string(s.id) + ", i32 " + std::to_string(s.reg) + ", i1 false)\n";
    m.t.insert(brace + 2, handles);

    std::string pre;
    auto need_type = [&](const std::string& name, const std::string& body) {
        if (m.t.find("\n" + name + " = type") == std::string::npos &&
            ("\n" + pre).find("\n" + name + " = type") == std::string::npos)
            pre += name + " = type " + body + "\n";
    };
    auto need_decl = [&](const char* name, const char* decl) {
        const std::string key = std::string("@dx.op.") + name + "(i32,";
        const std::string call = std::string("@dx.op.") + name + "(i32 ";
        if (m.t.find(call) != std::string::npos && m.t.find(key) == std::string::npos &&
            pre.find(key) == std::string::npos)
            pre += std::string(decl) + "\n";
    };
    if (!srvs.empty()) {
        need_type("%dx.types.Handle", "{ i8* }");
        need_type("%dx.types.ResRet.f32", "{ float, float, float, float, i32 }");
        need_type(kTex1dType, std::string("{ <4 x float>, ") + kTex1dMips + " }");
        need_type(kTex1dMips, "{ i32 }");
        need_decl(
            "createHandle", "declare %dx.types.Handle @dx.op.createHandle(i32, i8, i32, i32, i1) nounwind readonly");
        need_decl("textureLoad.f32",
            "declare %dx.types.ResRet.f32 @dx.op.textureLoad.f32(i32, %dx.types.Handle, i32, i32, i32, i32, i32, i32, i32) nounwind readonly");
    }
    need_decl("storeOutput.f32", "declare void @dx.op.storeOutput.f32(i32, i32, i32, i8, float) nounwind");
    m.t.insert(def + 1, pre);

    why = std::to_string(ins.code.size()) + " instructions at " + std::to_string(sites.size()) + " site(s) " +
        (ins.at == RegexInsertAt::Entry ? "at the entry" : "before ret");
    for (const auto& [r, s] : srvs)
        why +=
            ", t" + std::to_string(r) + " read at t" + std::to_string(s.reg) + " (SRV id " + std::to_string(s.id) + ")";
    return true;
}

} // namespace

bool RegexDxilApply(
    const void* ps, size_t size, const RegexInsert& ins, const std::vector<RegexDxilSrv>& earlier, RegexDxilResult& out)
{
    out = RegexDxilResult();
    DxcCreateInstanceProc dxc = nullptr;
    DxcCreateInstanceProc dxil = nullptr;
    if (!Factories(dxc, dxil, out.why)) return false;
    if (!ps || size < 32) {
        out.why = "no shader bytes";
        return false;
    }
    Com<IDxcLibrary> lib;
    Com<IDxcCompiler> comp;
    Com<IDxcAssembler> as;
    Com<IDxcValidator> val;
    if (FAILED(dxc(CLSID_DxcLibrary, __uuidof(IDxcLibrary), (void**)&lib)) ||
        FAILED(dxc(CLSID_DxcCompiler, __uuidof(IDxcCompiler), (void**)&comp)) ||
        FAILED(dxc(CLSID_DxcAssembler, __uuidof(IDxcAssembler), (void**)&as)) ||
        FAILED(dxil(CLSID_DxcValidator, __uuidof(IDxcValidator), (void**)&val))) {
        out.why = "DxcCreateInstance failed";
        return false;
    }
    std::string dis;
    if (!DisassembleText(lib.p, comp.p, ps, size, dis, out.why)) return false;
    Module m;
    m.t = "\n" + dis;
    if (!Translate(m, ins, earlier, out)) {
        out.srvs.clear();
        out.why = "translate: " + out.why;
        return false;
    }
    const std::string inserted = out.why;
    out.ll_after = m.t;
    if (!AssembleSigned(lib.p, as.p, val.p, m.t, out.code, out.why)) {
        out.srvs.clear();
        return false;
    }
    out.why = inserted;
    return true;
}
