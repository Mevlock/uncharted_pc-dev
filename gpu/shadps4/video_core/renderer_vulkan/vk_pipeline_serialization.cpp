// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <xxhash.h>
#include "bbport_threads.h"
#include "bbport_overlay.h"
#include "bbport_benchmark.h"
#include "bbport_toggles.h"
#include "common/hash.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"
#include "common/serdes.h"
#include "common/thread.h"
#include "core/emulator_settings.h"
#include "shader_recompiler/frontend/control_flow_graph.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/cta_split.h"
#include "shader_recompiler/ir/passes/ir_passes.h"
#include "video_core/amdgpu/regs.h"
#include "video_core/cache_storage.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_pipeline_binary.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "bbport_focus_fix.h"
extern "C" void runtime_freeze_guest(int on); // runtime.h: the game's threads wait (1) or go on (0)
#include "bbport_nan_guard.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"

namespace Serialization {
/* You should increment versions below once corresponding serialization scheme is changed. */
static constexpr u32 ShaderBinaryVersion = 28u; // bbport: page table pointer from 32-bit halves (get_bda_pointer); object-motion position accesses bounded by the array (review 2026-11-27 #1); float atomic min/max branch fallback and the LDS bounds sink under the device limit (both from 0.3.6.59 again); object-motion buffer addresses from the push constants (MotionPushData); wave64 ballot slot pair; PKRTZ saturate; RCP_LEGACY sign; SAMPLE_CD derivatives; object-motion atomic stores; ReadConst windows sized by their offsets' range (srt.h); shadPS4 #5447, #5427, #5364, #5365 (CFG fallthrough), #5429 (LDS barriers); page table watch bit; WorkgroupSplit (Umar-Qayyum-dev)
static constexpr u32 ShaderMetaVersion = 17u; // bbport: exact variant key (StageSpecialization::DropUnreadState: coherent only on written buffers, step rates only when read); Info::vs_step_rate_inputs/reads; Info and PersistentSrtInfo written field by field (deterministic metas)
static constexpr u32 PipelineKeyVersion = 8u; // bbport: GraphicsPipelineKey::split_sets; Info layout (cs_split_eligible)
// bbport: translator options that change the shaders it produces are part of the stored version,
// so switching one retranslates the shaders instead of reusing the cached ones.
/// Translator switches read where they are used; each set to its non-default value sets a bit
/// (bits 28-31: the ReadConst window above reaches bit 27).
/// An A/B run with one of them saved its shaders under the normal version, and later default
/// runs loaded them (BB_LDS_BOUNDS=0 undid the U3 chapter 2 flicker fix; review 2026-11-01).
static u32 TranslatorSwitchBits() {
    static const u32 bits = [] {
        const auto set = [](const char* name) {
            const char* env = std::getenv(name);
            return env && env[0] == '1';
        };
        const char* lds = std::getenv("BB_LDS_BOUNDS");
        return (lds && std::atoi(lds) == 0 ? 1u << 28 : 0u) |
               (set("BB_NO_ADDR64") ? 1u << 29 : 0u) | (set("BB_SATURATE_NAN") ? 1u << 30 : 0u) |
               (set("BB_INLINE_FETCH") ? 1u << 31 : 0u);
    }();
    return bits;
}
static u32 TranslatedBinaryVersion() {
    // The optional 512-thread CTA split (BB_PASCAL_CTA_SPLIT, cta_split.h) changes one shader;
    // the ReadConst window size (BB_READCONST_WINDOW_DWORDS) changes every shader with one, and
    // BB_WAVE_LDS_BARRIERS=0 the compute shaders of larger workgroups.
    return ShaderBinaryVersion | (Shader::Gcn::ScopeSplitScalar() ? 0u : 0x10000u) |
           (Shader::CtaSplitEnabled() ? 0x20000u : 0u) |
           (Shader::WaveLdsBarriers() ? 0u : 0x40000u) |
           (Shader::ReadConstRange() ? 0u : 0x80000u) |
           ((Shader::ReadConstWindowDwords() >> 8) << 20) | TranslatorSwitchBits();
}
} // namespace Serialization

namespace Vulkan {

bool BbMovieShaderScaled(u64 pgm_hash); // vk_pipeline_cache.cpp

void RegisterPipelineData(const ComputePipelineKey& key,
                          ComputePipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{1}); // compute

    key.Serialize(ar);
    sdata.Serialize(ar);

    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey,
                                       fmt::format("c_{:#018x}", key.value), ar.TakeOff());
}

void RegisterPipelineData(const GraphicsPipelineKey& key, u64 hash,
                          GraphicsPipeline::SerializationSupport& sdata) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    Serialization::Archive ar{};
    Serialization::Writer pldata{ar};

    pldata.Write(Serialization::PipelineKeyVersion);
    pldata.Write(u32{0}); // graphics

    key.Serialize(ar);
    sdata.Serialize(ar);

    Storage::DataBase::Instance().Save(Storage::BlobType::PipelineKey,
                                       fmt::format("g_{:#018x}", hash), ar.TakeOff());
}

// bbport: a shader is cached as two files, its meta and its binary, saved one after the other. If
// Windows refuses to replace one of them (another thread reads it), the pair comes from two
// translations and the shader draws with another version's code (BilalReloaded's port saw a
// museum floor drawn flat red from one such pair). The meta keeps a checksum of the binary
// saved just before it on the same thread; a pair that doesn't match is translated again.
struct SavedBinary {
    u64 pgm_hash;
    size_t perm_idx;
    u64 checksum;
};
static thread_local SavedBinary t_saved_binary{};

// bbport (shader variant list): the inputs of the variant translated last on this thread, for its meta.
struct SavedInputs {
    u64 pgm_hash;
    size_t perm_idx;
    std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data;
    std::vector<Shader::UdRead> reads;
};
static thread_local SavedInputs t_saved_inputs{};

// bbport (BB_PREPARE_ONLY): the "prepared" marker waits for the cache writes (PrepareShadersWithoutWindow flushes
// them after the preparation ends; a marker written first survived a flush cut short and skipped the next page).
static std::mutex deferred_marker_mutex;
/// bbport (object motion twins): the prepared marker's words for a cache whose G-buffer pipelines' motion twins are
/// prepared too (WarmUpThread, step 5c).
static constexpr const char* MotionTwinsStamp = " motion-twins 2";
/// The stamp of the 0.3.6.68 test builds before the twin rule (MotionTwinRule, vk_pipeline_cache.h): every key that
/// could be a G-buffer draw by its depth and stages had a twin. Such a cache is prepared for everything but the twins:
/// its preparation page comes once, builds the twins inside the rule (from the driver's cache) and removes the stored
/// twins outside it.
static constexpr const char* MotionTwinsStampAll = " motion-twins 1";
static std::filesystem::path deferred_marker;
static std::string deferred_stamp;
static bool deferred_marker_announce = false; // the preparation (page or prepare-only) armed it: say if it fails
static bool deferred_marker_written = false; // the marker file was really written (not just no longer pending)

bool HasDeferredPreparedMarker() {
    std::scoped_lock lk{deferred_marker_mutex};
    return !deferred_marker.empty();
}

bool DeferredPreparedMarkerWritten() {
    std::scoped_lock lk{deferred_marker_mutex};
    return deferred_marker_written;
}

bool WriteDeferredPreparedMarker() {
    std::scoped_lock lk{deferred_marker_mutex};
    if (deferred_marker.empty() || Storage::DataBase::Instance().PendingWrites() != 0) {
        return false;
    }
    // A shader file that could not be saved: the cache is not complete, so no marker (the next start prepares what
    // is missing instead of trusting it).
    if (const u64 failed = Storage::DataBase::Instance().FailedWrites()) {
        // On a start that was already prepared the marker file stays, so the next start prepares nothing: no line.
        if (deferred_marker_announce) {
            std::printf("Preparation: %llu shader files could not be saved: no prepared marker (the next start "
                        "prepares what is missing)\n", static_cast<unsigned long long>(failed));
        }
        deferred_marker.clear();
        return false;
    }
    // bbport (pack cache): the marker names the pack it was written against, after everything written to it is on
    // the disk (flushed); written beside and renamed into place. A game that only reads the cache (another one
    // writes it) leaves no marker.
    auto& db = Storage::DataBase::Instance();
    const std::string pack_id = db.PackIdText();
    // The same marker is there already (an ordinary start of a prepared cache): nothing to write and no flush (what
    // this start added is not what the marker counts on; if a power cut takes it, the next start builds it again).
    const std::string content =
        deferred_stamp + "\npack " + pack_id + "\n" + Storage::DataBase::MarkerIdentity + "\n";
    if (!pack_id.empty()) {
        std::ifstream existing{deferred_marker, std::ios::binary};
        const std::string have{std::istreambuf_iterator<char>(existing), {}};
        if (have == content) {
            deferred_marker.clear();
            deferred_marker_written = true;
            return true;
        }
    }
    if (!db.CanSave() || pack_id.empty() || !db.Sync()) {
        if (deferred_marker_announce) {
            std::printf("Preparation: the shader cache could not be written to the disk: no prepared marker\n");
        }
        deferred_marker.clear();
        return false;
    }
    auto tmp = deferred_marker;
    tmp += ".tmp";
    std::FILE* f = std::fopen(tmp.string().c_str(), "wb");
    if (!f) {
        return false;
    }
    std::fputs(content.c_str(), f);
    bool closed = std::fflush(f) == 0;
    closed = std::fclose(f) == 0 && closed;
    std::error_code ec;
    if (closed) {
        std::filesystem::rename(tmp, deferred_marker, ec);
    }
    if (!closed || ec) {
        std::filesystem::remove(tmp, ec);
        closed = false;
    }
    deferred_marker.clear();
    deferred_marker_written = closed;
    return closed;
}

void RegisterShaderInputs(const Shader::Info& info, const std::vector<Shader::UdRead>& reads,
                          size_t perm_idx) {
    t_saved_inputs.pgm_hash = info.pgm_hash;
    t_saved_inputs.perm_idx = perm_idx;
    t_saved_inputs.user_data.fill(0);
    std::memcpy(t_saved_inputs.user_data.data(), info.user_data.data(),
                std::min(info.user_data.size_bytes(), sizeof(t_saved_inputs.user_data)));
    t_saved_inputs.reads = reads;
}

static u64 BinaryChecksum(const std::vector<u32>& spv) {
    return XXH3_64bits(spv.data(), spv.size() * sizeof(u32)) | 1; // 0: no binary saved
}

void RegisterShaderMeta(const Shader::Info& info,
                        const std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                        const Shader::StageSpecialization& spec, size_t perm_hash,
                        size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }
    // bbport: vertex shaders with the BB_VS_CHECK instrumentation embed a session-local address.
    if (Shader::VertexCheck::address && info.hw_stage == Shader::HwStage::Vertex) {
        return;
    }

    Serialization::Archive ar;
    Serialization::Writer meta{ar};

    meta.Write(Serialization::ShaderMetaVersion);
    meta.Write(Serialization::TranslatedBinaryVersion());

    meta.Write(perm_hash);
    meta.Write(perm_idx);
    const bool same = t_saved_binary.pgm_hash == info.pgm_hash && t_saved_binary.perm_idx == perm_idx;
    meta.Write(same ? t_saved_binary.checksum : u64{0});

    spec.Serialize(ar);
    info.Serialize(ar);
    // bbport (shader variant list): the translation inputs, when this thread just translated this variant.
    const bool inputs = t_saved_inputs.pgm_hash == info.pgm_hash && t_saved_inputs.perm_idx == perm_idx;
    meta.Write(u32{inputs ? 1u : 0u});
    if (inputs) {
        meta.Write(t_saved_inputs.user_data.data(), sizeof(t_saved_inputs.user_data));
        meta.Write(t_saved_inputs.reads);
    }

    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderMeta,
                                       fmt::format("{:#018x}", perm_hash), ar.TakeOff());
}

/// bbport: a full preparation in play saves what it prepared under the page (BB_PREP_PAGE_SAVE=0: behind the game).
static bool PageSavesShaders() {
    static const bool on = [] {
        const char* env = std::getenv("BB_PREP_PAGE_SAVE");
        return !(env && env[0] == '0');
    }();
    return on;
}

/// The shader cache name of a translated variant. Shaders whose translation depends on a switch
/// without a cache version bit (BB_EFFECT_LOOP_CLAMP) get a suffix: binaries saved before it (or
/// with it off) are not taken for it, and the rest of the cache is kept.
static std::string BinaryName(u64 pgm_hash, size_t perm_idx) {
    // _bs1 (BB_SCOPE_SPLIT_BARRIER): the shaders whose barriers it moves out of a branch. Shader
    // preparation of all three games' lists with BB_BARRIER_CHECK=1 found one: U3's shadow-filter
    // prefix sum cs f8fa9165 (the Intel GPU hang). Only it is translated again, not the whole cache.
    if (pgm_hash == 0xf8fa9165 && Shader::Gcn::ScopeSplitBarrier()) {
        return fmt::format("{:#018x}_{}_bs1", pgm_hash, perm_idx);
    }
    // _se5 / _se7 (BB_SUN_SHADOW_EDGES): the sun shadow resolve shader with its filter over 5 x 5 or
    // 7 x 7 samples (sun_shadow_edges_pass.cpp); the game's own keeps the plain name.
    // The name also carries the pass's version, and a binary under it counts only with the wider
    // filter's gathers in it (EdgesBinary): the first build saved the game's own filter under _se5
    // when its pass refused the shader, and the fixed pass then never ran.
    if (const u32 block = Shader::Optimization::SunShadowEdges(pgm_hash)) {
        return fmt::format("{:#018x}_{}_se{}v{}", pgm_hash, perm_idx, block,
                           Shader::Optimization::SunShadowEdgesVersion);
    }
    // _lc2: pixel shader 689d1af9 (its first clamp builds patched nothing; not to be taken).
    return Shader::Optimization::EffectLoopClamp(pgm_hash)
               ? fmt::format("{:#018x}_{}_{}", pgm_hash, perm_idx,
                             pgm_hash == 0x689d1af9 ? "lc2" : "lc1")
               : fmt::format("{:#018x}_{}", pgm_hash, perm_idx);
}

/// Whether `spv` is what its cache name says. A shader with wider sun shadow edges (BinaryName's
/// _se names) has the compare-gathers of both its lookups: 2 x 9 for 5 x 5, 2 x 16 for 7 x 7. A
/// translation the pass left alone (the game's own 2 x 4) is not saved under that name and not
/// taken from it: the shader is translated again, so a changed pass always gets to run.
static bool EdgesBinary(u64 pgm_hash, const std::vector<u32>& spv) {
    const u32 block = Shader::Optimization::SunShadowEdges(pgm_hash);
    if (block == 0) {
        return true;
    }
    constexpr u32 OpImageDrefGather = 97;
    u32 gathers = 0;
    for (size_t at = 5; at < spv.size();) {
        const u32 words = spv[at] >> 16;
        if (words == 0) {
            return false;
        }
        gathers += (spv[at] & 0xffff) == OpImageDrefGather;
        at += words;
    }
    const u32 side = (block + 1) / 2;
    return gathers == 2 * side * side;
}

/// A stored translation by its cache name; empty when there is none, or not the one the name says.
static void LoadBinary(Storage::DataBase& db, u64 pgm_hash, size_t perm_idx, std::vector<u32>& spv) {
    db.Load(Storage::BlobType::ShaderBinary, BinaryName(pgm_hash, perm_idx), spv);
    if (!spv.empty() && !EdgesBinary(pgm_hash, spv)) {
        spv.clear();
    }
}

void RegisterShaderBinary(std::vector<u32>&& spv, u64 pgm_hash, size_t perm_idx) {
    if (!Storage::DataBase::Instance().IsOpened()) {
        return;
    }

    t_saved_binary = {pgm_hash, perm_idx, BinaryChecksum(spv)};
    if (!EdgesBinary(pgm_hash, spv)) {
        return; // the game's own filter: never under the wider edges' name
    }
    Storage::DataBase::Instance().Save(Storage::BlobType::ShaderBinary,
                                       BinaryName(pgm_hash, perm_idx),
                                       std::move(spv));
}

bool LoadStoredShaderBinary(u64 pgm_hash, std::vector<u32>& spv) {
    auto& db = Storage::DataBase::Instance();
    if (!db.IsOpened()) {
        return false;
    }
    // Any permutation: they differ in their specialisation, not in what the code reads.
    for (size_t perm_idx = 0; perm_idx < Program::MaxPermutations; ++perm_idx) {
        spv.clear();
        LoadBinary(db, pgm_hash, perm_idx, spv);
        if (!spv.empty()) {
            return true;
        }
    }
    return false;
}

/// bbport (shader variant list): the translation inputs stored with a variant's meta.
struct ShaderInputs {
    bool present = false;
    std::array<u32, Shader::ShaderParams::NumShaderUserData> user_data{};
    std::vector<Shader::UdRead> reads;
};

bool LoadShaderMeta(Serialization::Archive& ar, Shader::Info& info,
                    std::optional<Shader::Gcn::FetchShaderData>& fetch_shader_data,
                    Shader::StageSpecialization& spec, size_t& perm_idx,
                    u64* binary_checksum = nullptr, ShaderInputs* inputs = nullptr) {
    Serialization::Reader meta{ar};

    u32 meta_version{};
    meta.Read(meta_version);
    // bbport (variant lists from players' caches, BB_SPEC_DUMP only): metas of versions 12-14 hold the same
    // specialization (v13 changed the binary only, v14 appended translation inputs, v15 a bit that reads 0 before);
    // their binary version is not checked (the dump needs the specialization, not the binary).
    static const bool legacy = std::getenv("BB_SPEC_DUMP") != nullptr;
    if (meta_version != Serialization::ShaderMetaVersion &&
        !(legacy && meta_version >= 12 && meta_version < Serialization::ShaderMetaVersion)) {
        return false;
    }

    u32 binary_version{};
    meta.Read(binary_version);
    if (binary_version != Serialization::TranslatedBinaryVersion() && !legacy) {
        return false;
    }

    u64 perm_hash_ar{};
    meta.Read(perm_hash_ar);
    meta.Read(perm_idx);
    u64 checksum{};
    meta.Read(checksum);
    if (binary_checksum) {
        *binary_checksum = checksum;
    }

    spec.Deserialize(ar);
    if (meta_version < 17 ? !info.DeserializeRaw(ar) : !info.Deserialize(ar)) {
        return false;
    }
    u32 has_inputs{};
    if (meta_version >= 14) {
        meta.Read(has_inputs);
    }
    if (has_inputs) {
        ShaderInputs scratch;
        ShaderInputs& in = inputs ? *inputs : scratch;
        in.present = true;
        meta.Read(in.user_data.data(), sizeof(in.user_data));
        meta.Read(in.reads);
    }

    // bbport: a meta shorter than its fields (Serialization::Archive::Failed): stale, removed and translated again,
    // never an assert at every start.
    if (ar.Failed()) {
        return false;
    }
    // bbport: BB_VS_CHECK instruments every vertex shader: none comes from the cache.
    if (info.hw_stage == Shader::HwStage::Vertex && Shader::VertexCheck::address) {
        return false;
    }

    fetch_shader_data = spec.fetch_shader_data;
    return true;
}

void ComputePipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};
    key.Write(value);
}

bool ComputePipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};
    key.Read(value);
    return true;
}

void ComputePipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    // Nothing here yet
    return;
}

bool ComputePipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    // Nothing here yet
    return true;
}

void GraphicsPipelineKey::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer key{ar};

    key.Write(this, sizeof(*this));
}

bool GraphicsPipelineKey::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader key{ar};

    key.Read(this, sizeof(*this));
    return true;
}

void GraphicsPipeline::SerializationSupport::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer sdata{ar};

    sdata.Write(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Write(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Write(&divisors, sizeof(divisors));
    sdata.Write(multisampling);
    sdata.Write(tcs);
    sdata.Write(tes);
}

bool GraphicsPipeline::SerializationSupport::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader sdata{ar};

    sdata.Read(&vertex_attributes, sizeof(vertex_attributes));
    sdata.Read(&vertex_bindings, sizeof(vertex_bindings));
    sdata.Read(&divisors, sizeof(divisors));
    sdata.Read(multisampling);
    sdata.Read(tcs);
    sdata.Read(tes);
    return true;
}

namespace {

/// Runs fn(i) for i in [0, count) on up to `threads` threads (the caller is one of them).
template <typename Fn>
void ParallelFor(size_t count, u32 threads, Fn&& fn) {
    if (count == 0) {
        return;
    }
    threads = static_cast<u32>(std::max<size_t>(1, std::min<size_t>(threads, count)));
    std::atomic<size_t> next{0};
    const auto run = [&] {
        for (size_t i = next.fetch_add(1); i < count; i = next.fetch_add(1)) {
            fn(i);
        }
    };
    std::vector<std::thread> pool;
    for (u32 t = 1; t < threads; ++t) {
        pool.emplace_back([&] {
            BbThreads::MakeBelowNormal();
            run();
        });
    }
    run();
    for (auto& thread : pool) {
        thread.join();
    }
}

/// One stored shader permutation, read from the cache.
struct LoadedStage {
    std::unique_ptr<Program> program; ///< holds the stored Info until it is inserted
    Shader::StageSpecialization spec;
    size_t perm_idx{};
    vk::ShaderModule module{};
    bool parsed = false; ///< metadata read: its permutation slot is known
    /// bbport (object motion twins): a twin's stage with the characters' vectors on: its module is made after the
    /// start-up hold (step 5d), off the path to the game's first frame.
    bool deferred = false;
    /// bbport: a stored meta this build cannot read (another meta or translator version). Its number is not reserved,
    /// so the game's next new permutation of the shader takes it; the keys naming the old one are removed.
    bool stale = false;
    // Filled by the serial insertion:
    Program* owner{};
    std::optional<Shader::Gcn::FetchShaderData> fetch_shader{};
    bool ready = false; ///< owner and module are usable
    // bbport (shader variant list): no stored binary, but the translation inputs are known.
    ShaderInputs inputs{};
    u64 checksum{};
    bool replay = false;
    u64 pgm_hash{};
    Shader::HwStage hw_stage{};
    Shader::SwStage sw_stage{};
    std::vector<u32> flat; ///< the stored flattened user-data tables
    std::unique_ptr<Shader::Info> stored_info; ///< BB_VARIANT_SYNTH: its resource lists
};

/// bbport (shader variant list, BB_VARIANT_SYNTH=1): descriptor tables made from a variant's specialization alone, in
/// place of the recorded ones: each bound resource gets a made-up descriptor at its stored location carrying only what
/// the specialization keeps (view type, sRGB/integer, buffer stride/format/swizzle, sampler flags). If translation
/// gives the same binary from these, predicted variants (no recording at all) can be translated the same way.
static std::vector<u32> SynthesizeFlatBuffer(const Shader::Info& info,
                                             const Shader::StageSpecialization& spec,
                                             size_t size, bool copy_mtype) {
    // The stored Info still holds the recorded tables: the diagnostic mode reads them.
    const Shader::Info* recorded = copy_mtype ? &info : nullptr;
    std::vector<u32> flat(size, 0);
    const auto put = [&](const auto& fetch, const auto& value) {
        const auto* dwords = reinterpret_cast<const u32*>(&value);
        u8 mask = fetch.load_mask;
        for (size_t k = 0; k < fetch.N; ++k, mask >>= 1) {
            if ((mask & 1) && fetch.offsets[k] < flat.size()) {
                flat[fetch.offsets[k]] = dwords[k];
            }
        }
    };
    u32 binding = 0;
    for (size_t i = 0; i < info.buffers.size(); ++i, ++binding) {
        if (!spec.bitset.test(binding) || i >= spec.buffers.size()) {
            continue;
        }
        const auto& s = spec.buffers[i];
        AmdGpu::Buffer buffer{};
        buffer.base_address = 0x100000;
        buffer.num_records = 0x10000;
        buffer.stride = s.stride;
        buffer.swizzle_enable = s.swizzle_enable;
        buffer.dst_sel_x = u32(AmdGpu::CompSwizzle::Red);
        buffer.dst_sel_y = u32(AmdGpu::CompSwizzle::Green);
        buffer.dst_sel_z = u32(AmdGpu::CompSwizzle::Blue);
        buffer.dst_sel_w = u32(AmdGpu::CompSwizzle::Alpha);
        if (s.is_formatted) {
            buffer.data_format = s.data_format;
            buffer.num_format = s.num_format;
            buffer.dst_sel_x = u32(s.dst_select.r);
            buffer.dst_sel_y = u32(s.dst_select.g);
            buffer.dst_sel_z = u32(s.dst_select.b);
            buffer.dst_sel_w = u32(s.dst_select.a);
        }
        if (s.swizzle_enable) {
            buffer.index_stride = s.index_stride;
            buffer.element_size = s.element_size;
        }
        buffer.mtype = s.coherent ? 3 : 0;
        // Diagnostic (BB_VARIANT_SYNTH=2): the memory type of the recorded descriptor.
        if (recorded) {
            buffer.mtype = info.buffers[i].GetSharp(*recorded).mtype;
        }
        put(info.buffers[i].sharp_fetch, buffer);
    }
    for (size_t i = 0; i < info.images.size(); ++i, ++binding) {
        if (!spec.bitset.test(binding) || i >= spec.images.size()) {
            continue;
        }
        const auto& s = spec.images[i];
        auto image = AmdGpu::Image::Null(info.images[i].is_depth);
        image.base_address = 0x1000;
        image.width = 255;
        image.height = 255;
        image.type = u64(s.is_cube ? AmdGpu::ImageType::Cube : s.type);
        if (s.is_srgb) {
            image.num_format = u64(AmdGpu::NumberFormat::Srgb);
        } else if (s.is_integer) {
            image.num_format = u64(AmdGpu::NumberFormat::Uint);
        }
        if (s.is_storage) {
            image.dst_sel_x = u64(s.dst_select.r);
            image.dst_sel_y = u64(s.dst_select.g);
            image.dst_sel_z = u64(s.dst_select.b);
            image.dst_sel_w = u64(s.dst_select.a);
        }
        put(info.images[i].sharp_fetch, image);
    }
    for (size_t i = 0; i < info.samplers.size() && i < spec.samplers.size(); ++i) {
        AmdGpu::Sampler sampler{};
        sampler.force_unnormalized.Assign(spec.samplers[i].force_unnormalized);
        sampler.force_degamma.Assign(spec.samplers[i].force_degamma);
        put(info.samplers[i].sharp_fetch, sampler);
    }
    return flat;
}

/// bbport (shader variant list, BB_VARIANT_LIST): the descriptors of a variant's resources made from its
/// specialization, by resource index (Shader::SharpOverride), for building it with no game memory at all.
static Shader::SharpOverride MakeSharpOverride(const Shader::StageSpecialization& spec) {
    Shader::SharpOverride ov;
    u32 binding = 0;
    for (const auto& s : spec.buffers) {
        AmdGpu::Buffer buffer{};
        if (spec.bitset.test(binding++)) {
            buffer.base_address = 0x100000;
            buffer.num_records = 0x10000;
            buffer.stride = s.stride;
            buffer.swizzle_enable = s.swizzle_enable;
            buffer.dst_sel_x = u32(AmdGpu::CompSwizzle::Red);
            buffer.dst_sel_y = u32(AmdGpu::CompSwizzle::Green);
            buffer.dst_sel_z = u32(AmdGpu::CompSwizzle::Blue);
            buffer.dst_sel_w = u32(AmdGpu::CompSwizzle::Alpha);
            if (s.is_formatted) {
                buffer.data_format = s.data_format;
                buffer.num_format = s.num_format;
                buffer.dst_sel_x = u32(s.dst_select.r);
                buffer.dst_sel_y = u32(s.dst_select.g);
                buffer.dst_sel_z = u32(s.dst_select.b);
                buffer.dst_sel_w = u32(s.dst_select.a);
            }
            if (s.swizzle_enable) {
                buffer.index_stride = s.index_stride;
                buffer.element_size = s.element_size;
            }
            buffer.mtype = s.coherent ? 3 : 0;
        }
        ov.buffers.push_back(buffer);
    }
    for (const auto& s : spec.images) {
        AmdGpu::Image image{};
        if (spec.bitset.test(binding++)) {
            image = AmdGpu::Image::Null(false);
            image.base_address = 0x1000;
            image.width = 255;
            image.height = 255;
            image.type = u64(s.is_cube ? AmdGpu::ImageType::Cube : s.type);
            if (s.is_srgb) {
                image.num_format = u64(AmdGpu::NumberFormat::Srgb);
            } else if (s.is_integer) {
                image.num_format = u64(AmdGpu::NumberFormat::Uint);
            }
            if (s.is_storage) {
                image.dst_sel_x = u64(s.dst_select.r);
                image.dst_sel_y = u64(s.dst_select.g);
                image.dst_sel_z = u64(s.dst_select.b);
                image.dst_sel_w = u64(s.dst_select.a);
            }
        }
        ov.images.push_back(image);
    }
    for (const auto& s : spec.samplers) {
        AmdGpu::Sampler sampler{};
        sampler.force_unnormalized.Assign(s.force_unnormalized);
        sampler.force_degamma.Assign(s.force_degamma);
        ov.samplers.push_back(sampler);
    }
    return ov;
}

/// One variant as a text line (BB_VARIANT_LIST): what the game files cannot give, nothing else. Fields are
/// tab-separated key=value; structures are hex of their bytes, lists '|'-separated:
/// h shader hash, hw/sw stage, perm, ck binary checksum (reference only); cb color buffers, in input linkage,
/// fsx dual-source.clip-distance.samples.motion; vsx clip-disable.user-clip-planes.motion.squeeze.depth-emulation;
/// sw software-stage part; start bindings; bits bound resources; buf/img/samp/attr/fm specializations; fetch.
static std::string HexBytes(const void* data, size_t size) {
    std::string out;
    const auto* b = static_cast<const u8*>(data);
    for (size_t i = 0; i < size; ++i) {
        out += fmt::format("{:02x}", b[i]);
    }
    return out;
}

static bool UnhexBytes(std::string_view hex, void* data, size_t size) {
    if (hex.size() != size * 2) {
        return false;
    }
    auto* b = static_cast<u8*>(data);
    for (size_t i = 0; i < size; ++i) {
        b[i] = u8(std::stoul(std::string{hex.substr(i * 2, 2)}, nullptr, 16));
    }
    return true;
}

template <typename T>
static std::string HexList(const T& list) {
    std::string out;
    for (const auto& e : list) {
        out += HexBytes(&e, sizeof(e)) + "|";
    }
    return out;
}

template <typename T>
static bool UnhexList(std::string_view text, T& list) {
    list.clear();
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t end = text.find('|', pos);
        auto& e = list.emplace_back();
        if (!UnhexBytes(text.substr(pos, end - pos), &e, sizeof(e))) {
            return false;
        }
        pos = end == std::string_view::npos ? text.size() : end + 1;
    }
    return true;
}

static std::string VariantLine(u64 hash, size_t perm, u64 checksum,
                               const Shader::StageSpecialization& spec) {
    const auto& rt = spec.runtime_info;
    std::string line = fmt::format("h={:016x}\thw={}\tsw={}\tperm={}\tck={:016x}", hash, u32(rt.hw_stage),
                                   u32(rt.sw_stage), perm, checksum);
    if (rt.hw_stage == Shader::HwStage::Fragment) {
        const auto& fs = rt.hw.fs;
        line += "\tcb=" + HexList(fs.color_buffers);
        line += "\tin=";
        for (u32 i = 0; i < fs.num_inputs && i < fs.inputs.size(); ++i) {
            line += HexBytes(&fs.inputs[i], sizeof(fs.inputs[i])) + "|";
        }
        line += fmt::format("\tfsx={}.{}.{}.{}", u32(fs.dual_source_blending),
                            u32(fs.clip_distance_emulation), fs.num_samples, u32(fs.motion_vectors));
    } else if (rt.hw_stage == Shader::HwStage::Vertex) {
        const auto& vs = rt.hw.vs;
        line += fmt::format("\tvsx={}.{}.{}.{:x}.{}", u32(vs.clip_disable), vs.user_clip_plane_mask,
                            u32(vs.motion_vectors), vs.ui_squeeze_bits,
                            u32(vs.emulate_depth_negative_one_to_one));
    }
    line += "\tswi=" + HexBytes(&rt.sw, sizeof(rt.sw));
    line += "\tstart=" + HexBytes(&spec.start, sizeof(spec.start));
    line += "\tbits=" + spec.bitset.to_string();
    line += "\tbuf=" + HexList(spec.buffers);
    line += "\timg=" + HexList(spec.images);
    line += "\tsamp=" + HexList(spec.samplers);
    line += "\tattr=" + HexList(spec.vs_attribs);
    line += "\tfm=" + HexList(spec.fmasks);
    line += "\tfetch=";
    if (spec.fetch_shader_data) {
        Serialization::Archive ar;
        spec.fetch_shader_data->Serialize(ar);
        const auto bytes = ar.TakeOff();
        line += HexBytes(bytes.data(), bytes.size());
    }
    return line;
}

} // namespace

struct ListedVariant {
    u64 hash{};
    size_t perm{};
    std::vector<u64> checksums; ///< reference binaries (any one counts)
    Shader::StageSpecialization spec;
    /// A predicted line: image setups by descriptor-table slot (imgslot=) instead of in translation order.
    std::vector<Shader::ImageSpecialization> slot_images;
    bool by_slot = false;
    /// startps=<hash>.<perm>: a vertex shader whose bindings start where that listed pixel shader's end (the stage
    /// bound before it), worked out when the pixel shader is built.
    bool start_from_ps = false;
    u64 start_ps_hash{};
    size_t start_ps_perm{};
};

namespace {

/// bbport: a variant line without its number and reference checksums (perm=, ck=) and a trailing CR: two lines with
/// the same body describe the same variant.
static std::string ListLineBody(std::string_view line) {
    std::string out;
    size_t pos = 0;
    while (pos <= line.size()) {
        size_t end = line.find('\t', pos);
        if (end == std::string_view::npos) {
            end = line.size();
        }
        auto field = line.substr(pos, end - pos);
        if (!field.empty() && field.back() == '\r') {
            field.remove_suffix(1);
        }
        if (!field.empty() && !field.starts_with("perm=") && !field.starts_with("ck=")) {
            if (!out.empty()) {
                out += '\t';
            }
            out += field;
        }
        pos = end + 1;
    }
    return out;
}

static std::optional<ListedVariant> ParseVariantLine(const std::string& line) {
    std::map<std::string, std::string> f;
    size_t pos = 0;
    while (pos < line.size()) {
        size_t end = line.find('\t', pos);
        if (end == std::string::npos) {
            end = line.size();
        }
        const auto field = line.substr(pos, end - pos);
        const auto eq = field.find('=');
        if (eq != std::string::npos) {
            f[field.substr(0, eq)] = field.substr(eq + 1);
        }
        pos = end + 1;
    }
    if (!f.contains("h") || !f.contains("hw")) {
        return std::nullopt;
    }
    try {
        ListedVariant v;
        v.hash = std::stoull(f["h"], nullptr, 16);
        v.perm = f.contains("perm") ? std::stoull(f["perm"]) : 0;
        for (size_t a = 0; f.contains("ck") && a < f["ck"].size();) {
            const size_t b = std::min(f["ck"].find(',', a), f["ck"].size());
            v.checksums.push_back(std::stoull(f["ck"].substr(a, b - a), nullptr, 16));
            a = b + 1;
        }
        auto& rt = v.spec.runtime_info;
        rt.Initialize(Shader::HwStage(std::stoul(f["hw"])), Shader::SwStage(std::stoul(f["sw"])));
        if (rt.hw_stage == Shader::HwStage::Fragment) {
            auto& fs = rt.hw.fs;
            std::vector<Shader::PsColorBuffer> cbs;
            if (!UnhexList(f["cb"], cbs) || cbs.size() != fs.color_buffers.size()) {
                return std::nullopt;
            }
            std::ranges::copy(cbs, fs.color_buffers.begin());
            // No in=: each input reads the vertex output of its own index (what the game's linkage gives).
            if (!f.contains("in")) {
                for (u32 i = 0; i < fs.inputs.size(); ++i) {
                    fs.inputs[i] = {.param_index = u8(i)};
                }
            } else {
                std::vector<Shader::HwFragmentRuntimeInfo::PsInput> inputs;
                if (!UnhexList(f["in"], inputs) || inputs.size() > fs.inputs.size()) {
                    return std::nullopt;
                }
                std::ranges::copy(inputs, fs.inputs.begin());
            }
            unsigned dual = 0, cde = 0, samples = 1, motion = 0;
            std::sscanf(f["fsx"].c_str(), "%u.%u.%u.%u", &dual, &cde, &samples, &motion);
            fs.dual_source_blending = dual;
            fs.clip_distance_emulation = cde;
            fs.num_samples = u8(samples);
            fs.motion_vectors = motion;
        } else if (rt.hw_stage == Shader::HwStage::Vertex) {
            auto& vs = rt.hw.vs;
            unsigned clip = 0, ucp = 0, motion = 0, squeeze = 0, neg = 0;
            std::sscanf(f["vsx"].c_str(), "%u.%u.%u.%x.%u", &clip, &ucp, &motion, &squeeze, &neg);
            vs.clip_disable = clip;
            vs.user_clip_plane_mask = ucp;
            vs.motion_vectors = motion;
            vs.ui_squeeze_bits = squeeze;
            vs.emulate_depth_negative_one_to_one = neg;
        }
        // Missing fields take their usual values (zero software-stage part and bindings, no buffers, default samplers).
        if ((f.contains("swi") && !UnhexBytes(f["swi"], &rt.sw, sizeof(rt.sw))) ||
            (f.contains("start") && !UnhexBytes(f["start"], &v.spec.start, sizeof(v.spec.start)))) {
            return std::nullopt;
        }
        if (f.contains("startps")) {
            const auto dot = f["startps"].find('.');
            v.start_from_ps = true;
            v.start_ps_hash = std::stoull(f["startps"].substr(0, dot), nullptr, 16);
            v.start_ps_perm = dot == std::string::npos ? 0 : std::stoull(f["startps"].substr(dot + 1));
        }
        if (f.contains("imgslot")) {
            v.by_slot = true;
            if (!UnhexList(f["imgslot"], v.slot_images)) {
                return std::nullopt;
            }
        }
        v.spec.bitset = std::bitset<Shader::StageSpecialization::MaxStageResources>(f["bits"]);
        if (!UnhexList(f["buf"], v.spec.buffers) || !UnhexList(f["img"], v.spec.images) ||
            !UnhexList(f["samp"], v.spec.samplers) || !UnhexList(f["attr"], v.spec.vs_attribs) ||
            !UnhexList(f["fm"], v.spec.fmasks)) {
            return std::nullopt;
        }
        if (!f["fetch"].empty()) {
            std::vector<u8> bytes(f["fetch"].size() / 2);
            UnhexBytes(f["fetch"], bytes.data(), bytes.size());
            Serialization::Archive ar{std::move(bytes)};
            Shader::Gcn::FetchShaderData fetch;
            if (!fetch.Deserialize(ar)) {
                return std::nullopt;
            }
            v.spec.fetch_shader_data = fetch;
        }
        return v;
    } catch (...) {
        return std::nullopt;
    }
}

/// bbport (shader variant list): where a shader sits in the game's files: a file under BB_APP0_DIR and the offset of
/// its OrbShdr binary info block (shader_hash = the port's program hash, length = code bytes). The shaders sit there
/// uncompressed; the locations are the same for every copy of a game version.
struct ShaderLocation {
    u32 file;
    u64 at;
    u32 length;
};
struct ShaderLocations {
    std::vector<std::string> files; ///< relative to BB_APP0_DIR, '/' separated
    std::unordered_map<u64, ShaderLocation> shaders; ///< the copy the code is read from (the first found)
    /// The same shaders' copies under other top folders (the games share some, e.g. U1's and U2's particle shaders in
    /// u1data and u2data): which games use a shader, for building each game's variant list. One per folder; never
    /// read for code.
    std::vector<std::pair<u64, ShaderLocation>> copies;
};

static std::filesystem::path ShaderLocationsPath(const std::filesystem::path& app0) {
    using namespace Common::FS;
    return GetUserPath(PathType::CacheDir) /
           ("shader_locations_" + app0.filename().string() + ".txt");
}

/// Text: "F <path>" lines number the files from 0, then "<hash hex> <file> <offset> <length>" per shader: the copy
/// read for its code first, then its copies under other top folders (older readers keep a hash's first line).
static ShaderLocations LoadShaderLocations(const std::filesystem::path& path) {
    ShaderLocations locations;
    std::FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        return locations;
    }
    char line[4096];
    while (std::fgets(line, sizeof(line), f)) {
        if (line[0] == 'F' && line[1] == ' ') {
            std::string name{line + 2};
            while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) {
                name.pop_back();
            }
            locations.files.push_back(std::move(name));
            continue;
        }
        unsigned long long hash, at;
        unsigned file, length;
        if (std::sscanf(line, "%llx %u %llu %u", &hash, &file, &at, &length) == 4 &&
            file < locations.files.size()) {
            const ShaderLocation loc{file, u64(at), length};
            if (!locations.shaders.emplace(hash, loc).second) {
                locations.copies.emplace_back(hash, loc);
            }
        }
    }
    std::fclose(f);
    return locations;
}

static void SaveShaderLocations(const std::filesystem::path& path, const ShaderLocations& locations) {
    const auto temp = std::filesystem::path{path}.concat(".tmp");
    std::FILE* f = _wfopen(temp.c_str(), L"wb");
    if (!f) {
        return;
    }
    for (const auto& name : locations.files) {
        std::fprintf(f, "F %s\n", name.c_str());
    }
    std::vector<std::pair<u64, ShaderLocation>> sorted(locations.shaders.begin(),
                                                       locations.shaders.end());
    sorted.insert(sorted.end(), locations.copies.begin(), locations.copies.end());
    // By hash; the copy read for code (in `shaders`) stays first among a hash's lines.
    std::ranges::stable_sort(sorted, {}, &std::pair<u64, ShaderLocation>::first);
    for (const auto& [hash, loc] : sorted) {
        std::fprintf(f, "%016llx %u %llu %u\n", (unsigned long long)hash, loc.file,
                     (unsigned long long)loc.at, loc.length);
    }
    const bool ok = std::fclose(f) == 0;
    std::error_code ec;
    if (ok) {
        std::filesystem::rename(temp, path, ec);
    } else {
        std::filesystem::remove(temp, ec);
    }
}

/// The code of the shader whose info block is at `at` in `f`, if that block still names `hash`. The code starts with
/// s_mov_b32 vcc_hi, n where the info block is (n + 1) * 2 dwords on (AmdGpu::SearchBinaryInfo), or ends at the block.
/// The shader type each shader's binary info block gives (0 pixel, 1 vertex, 4 compute), as its code is read.
static std::mutex g_shader_types_mutex;
static std::unordered_map<u64, u32> g_shader_types;

/// The binary info type of a hardware stage (99: none of the three).
static u32 ShaderTypeOf(Shader::HwStage stage) {
    return stage == Shader::HwStage::Fragment ? 0
           : stage == Shader::HwStage::Vertex ? 1
           : stage == Shader::HwStage::Compute ? 4
                                               : 99;
}

static std::optional<std::vector<u32>> ReadShaderCodeAt(std::FILE* f, u64 at, u64 hash, u32 length,
                                                       std::vector<u32>* registers = nullptr) {
    if (at < 8 || length < 8 || length >= (1u << 22)) {
        return std::nullopt;
    }
    const u64 window = std::min<u64>(at, u64(length) + 0x10000);
    std::vector<u8> bytes(window + 28);
    if (_fseeki64(f, s64(at - window), SEEK_SET) != 0 ||
        std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) {
        return std::nullopt;
    }
    u64 info_hash;
    std::memcpy(&info_hash, bytes.data() + window + 16, 8);
    if (std::memcmp(bytes.data() + window, "OrbShdr", 7) != 0 || info_hash != hash) {
        return std::nullopt;
    }
    {
        u32 bits;
        std::memcpy(&bits, bytes.data() + window + 8, 4);
        std::scoped_lock lk{g_shader_types_mutex};
        g_shader_types[hash] = (bits >> 2) & 0xF;
    }
    s64 start = -1;
    for (u64 back = 8; back <= window; ++back) {
        u32 w[2];
        std::memcpy(w, bytes.data() + window - back, 8);
        if (w[0] == 0xBEEB03FFu && (u64(w[1]) + 1) * 8 == back) {
            start = s64(window - back);
            break;
        }
    }
    if (start < 0 && length <= window) {
        start = s64(window - length);
    }
    if (start < 0 || u64(start) + length > bytes.size()) {
        return std::nullopt;
    }
    std::vector<u32> code(length / 4);
    std::memcpy(code.data(), bytes.data() + start, code.size() * 4);
    // The GNM stage registers sit right in front of the code, after a 0xffffffff address placeholder (PS: rsrc1,
    // rsrc2, z format, color format, input enable, input address, input control, barycentric control, depth shader
    // control, color mask; VS: rsrc1, rsrc2, output config, position format, clip output control; CS: rsrc1, rsrc2,
    // threads x, y, z), followed by the semantic table.
    if (registers) {
        registers->clear();
        const s64 head = std::max<s64>(0, start - 0x100);
        for (s64 o = start - 4; o >= head; o -= 4) {
            u32 w;
            std::memcpy(&w, bytes.data() + o, 4);
            if (w == 0xFFFFFFFFu) {
                registers->resize(size_t(start - o - 4) / 4);
                std::memcpy(registers->data(), bytes.data() + o + 4, registers->size() * 4);
                break;
            }
        }
    }
    return code;
}

/// Every shader info block in the game's files.
static ShaderLocations ScanShaderLocations(const std::filesystem::path& app0, u64* files_scanned) {
    ShaderLocations locations;
    // bbport: progress for the preparation page and the launcher's bar (phase 5, MiB read of MiB): the sizes first
    // (a directory listing, no reading), then every chunk read.
    u64 total_bytes = 0, read_bytes = 0;
    {
        std::error_code size_ec;
        for (auto it = std::filesystem::recursive_directory_iterator(app0, size_ec);
             !size_ec && it != std::filesystem::recursive_directory_iterator(); it.increment(size_ec)) {
            if (it->is_regular_file(size_ec)) {
                total_bytes += it->file_size(size_ec);
            }
        }
    }
    const u32 total_mib = u32(std::max<u64>(1, total_bytes >> 20));
    BbOverlay::SetScanProgress(0, total_mib);
    const auto t_scan = std::chrono::steady_clock::now();
    std::unordered_map<u64, std::vector<std::string>> tops; ///< the top folders a shader is noted under
    static constexpr size_t chunk = 64ull << 20;
    std::vector<char> buf(chunk + 64);
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(app0, ec);
         !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec) || it->file_size(ec) < 64) {
            continue;
        }
        std::FILE* f = _wfopen(it->path().c_str(), L"rb");
        if (!f) {
            continue;
        }
        ++*files_scanned;
        const u32 file = u32(locations.files.size());
        const auto relative = std::filesystem::relative(it->path(), app0, ec).generic_string();
        const auto top = relative.substr(0, relative.find('/'));
        bool any = false, added_copy = false;
        size_t carry = 0;
        u64 base = 0;
        while (true) {
            const size_t got = std::fread(buf.data() + carry, 1, chunk, f);
            const size_t have = carry + got;
            read_bytes += got;
            BbOverlay::SetScanProgress(u32(std::min<u64>(read_bytes >> 20, total_mib)), total_mib);
            if (have < 28) {
                break;
            }
            // The last 27 bytes go into the next chunk (an info block is 28).
            const size_t scan_end = have - 27;
            for (const char* p = buf.data();
                 (p = static_cast<const char*>(std::memchr(p, 'O', buf.data() + scan_end - p)));
                 ++p) {
                if (std::memcmp(p, "OrbShdr", 7) != 0) {
                    continue;
                }
                u32 bits;
                u64 hash;
                std::memcpy(&bits, p + 8, 4);
                std::memcpy(&hash, p + 16, 8);
                const u32 length = bits >> 8;
                if (hash && length >= 8 && length < (1u << 22)) {
                    const ShaderLocation loc{file, base + u64(p - buf.data()), length};
                    const bool added = locations.shaders.try_emplace(hash, loc).second;
                    // A copy under another top folder is noted once per folder.
                    auto& noted = tops[hash];
                    if (added) {
                        noted.push_back(top);
                    } else if (std::ranges::find(noted, top) == noted.end()) {
                        noted.push_back(top);
                        locations.copies.emplace_back(hash, loc);
                        added_copy = true;
                    }
                    any |= added;
                }
            }
            if (!got) {
                break;
            }
            carry = have - scan_end;
            std::memmove(buf.data(), buf.data() + scan_end, carry);
            base += scan_end;
        }
        std::fclose(f);
        if (any || added_copy) {
            locations.files.push_back(relative);
        }
    }
    BbOverlay::SetScanProgress(0, 0); // the scan is over
    std::printf("Shader locations: scanned %llu files, %.1f GB in %.0f s, %zu shaders found\n",
                static_cast<unsigned long long>(*files_scanned), double(read_bytes) / (1ull << 30),
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t_scan).count(),
                locations.shaders.size());
    std::fflush(stdout);
    return locations;
}

/// The code of the given shaders, from their saved locations; a scan of the game's files finds (and saves) the
/// locations when one is missing or no longer right. wanted_types (binary info type per hash, ShaderTypeOf): the
/// shader read for a hash must be of that type; when the first copy found is another one, the copies under other top
/// folders are read in turn. Two different shaders can share a hash: U2's pixel shader and U3's vertex shader
/// 000000008e11813d (EU and US, 1.00 and 1.02); the first found was U2's, so U3's listed vertex variant was never
/// built. (A scan notes one copy per top folder, so two shaders of one hash under the same top folder are still
/// one location.)
static std::unordered_map<u64, std::vector<u32>> ReadGameShaderCode(
    const std::set<u64>& wanted, u64* files_scanned,
    std::unordered_map<u64, std::vector<u32>>* registers = nullptr,
    const std::unordered_map<u64, u32>* wanted_types = nullptr) {
    std::unordered_map<u64, std::vector<u32>> found;
    const char* app0_env = std::getenv("BB_APP0_DIR");
    if (!app0_env || wanted.empty()) {
        return found;
    }
    const std::filesystem::path app0{app0_env};
    const auto locations_path = ShaderLocationsPath(app0);
    u32 stale = 0, opened = 0, unreadable = 0;
    // One game file open at a time (the C runtime allows about 512 at once; a level's shaders come from hundreds),
    // the shaders of each read in file order.
    const auto read_from = [&](const ShaderLocations& locations) {
        std::map<u32, std::vector<std::pair<u64, u64>>> by_file; // file -> (offset, hash)
        for (const u64 hash : wanted) {
            const auto it = locations.shaders.find(hash);
            if (!found.contains(hash) && it != locations.shaders.end()) {
                by_file[it->second.file].emplace_back(it->second.at, hash);
            }
        }
        std::vector<u64> missing; // shaders whose listed file is not in this copy
        for (auto& [file, shaders] : by_file) {
            std::FILE* f = _wfopen((app0 / locations.files[file]).c_str(), L"rb");
            if (!f) {
                for (const auto& [at, hash] : shaders) {
                    missing.push_back(hash);
                }
                continue;
            }
            std::ranges::sort(shaders);
            for (const auto& [at, hash] : shaders) {
                ++opened;
                std::vector<u32> regs;
                if (auto code = ReadShaderCodeAt(f, at, hash, locations.shaders.at(hash).length,
                                                 registers ? &regs : nullptr)) {
                    if (registers) {
                        (*registers)[hash] = std::move(regs);
                    }
                    found.emplace(hash, std::move(*code));
                } else {
                    ++unreadable;
                }
            }
            std::fclose(f);
        }
        // A listed file this copy does not have: the shader's copies under the other top folders, in turn (a game sold
        // on its own has its own u?data alone, and the collection's index lists a shader the games share under the
        // first game folder it was found in: EU Uncharted 3 CUSA03282 with the collection's EU 1.02 index). Only a
        // shader none of whose copies reads back counts as stale (the files are then scanned).
        if (!missing.empty()) {
            std::unordered_multimap<u64, ShaderLocation> others;
            for (const auto& [hash, loc] : locations.copies) {
                others.emplace(hash, loc);
            }
            u32 from_copies = 0;
            for (const u64 hash : missing) {
                bool read = false;
                const auto [b, e] = others.equal_range(hash);
                for (auto it = b; it != e && !read; ++it) {
                    std::FILE* c = _wfopen((app0 / locations.files[it->second.file]).c_str(), L"rb");
                    if (!c) {
                        continue;
                    }
                    ++opened;
                    std::vector<u32> regs;
                    if (auto code = ReadShaderCodeAt(c, it->second.at, hash, it->second.length,
                                                     registers ? &regs : nullptr)) {
                        if (registers) {
                            (*registers)[hash] = std::move(regs);
                        }
                        found.emplace(hash, std::move(*code));
                        read = true;
                    }
                    std::fclose(c);
                }
                if (read) {
                    ++from_copies;
                } else {
                    ++stale;
                }
            }
            std::printf("Shader locations: %zu shaders listed in files this copy does not have: %u read from their "
                        "copies in other game folders, %zu not\n",
                        missing.size(), from_copies, missing.size() - from_copies);
        }
        if (!wanted_types) {
            return;
        }
        // A hash whose shader read is not of the wanted type: its copies, in turn, until one is.
        for (const auto& [hash, loc] : locations.copies) {
            const auto type = wanted_types->find(hash);
            if (type == wanted_types->end() || !wanted.contains(hash)) {
                continue;
            }
            {
                std::scoped_lock lk{g_shader_types_mutex};
                const auto read = g_shader_types.find(hash);
                if (found.contains(hash) && read != g_shader_types.end() && read->second == type->second) {
                    continue;
                }
            }
            std::FILE* f = _wfopen((app0 / locations.files[loc.file]).c_str(), L"rb");
            if (!f) {
                continue;
            }
            std::vector<u32> regs;
            auto code = ReadShaderCodeAt(f, loc.at, hash, loc.length, registers ? &regs : nullptr);
            std::fclose(f);
            bool right;
            {
                std::scoped_lock lk{g_shader_types_mutex};
                right = code && g_shader_types[hash] == type->second;
            }
            if (!right) {
                continue;
            }
            if (registers) {
                (*registers)[hash] = std::move(regs);
            }
            found.insert_or_assign(hash, std::move(*code));
            std::printf("Shader locations: %016llx read from its copy in %s (the first copy found is another "
                        "stage's shader with the same hash)\n",
                        static_cast<unsigned long long>(hash), locations.files[loc.file].c_str());
        }
    };
    // The saved locations come from a scan of every game file: a shader missing there is not in the game files. Only
    // no saved locations, or one that no longer matches (the files changed), scans again.
    // BB_SHADER_LOCATIONS=<file> (the launcher passes the index shipped with the list for this release): used when none
    // is saved yet, so a first preparation does not read all the game files (60 GB for the collection). Should any of
    // its shaders not read back (other game files), the files are scanned as without it.
    auto saved = LoadShaderLocations(locations_path);
    bool shipped = false;
    if (saved.shaders.empty()) {
        if (const char* env = std::getenv("BB_SHADER_LOCATIONS")) {
            saved = LoadShaderLocations(std::filesystem::path{env});
            shipped = !saved.shaders.empty();
        }
    }
    read_from(saved);
    if (saved.shaders.empty() || stale > 0 || (shipped && unreadable > 0)) {
        std::printf("Shader locations: %s: scanning the game files\n",
                    saved.shaders.empty() ? "none saved"
                    : stale > 0           ? "a saved file cannot be opened"
                                          : "the shipped index does not match these files");
        unreadable = 0;
        const auto scanned = ScanShaderLocations(app0, files_scanned);
        read_from(scanned);
        SaveShaderLocations(locations_path, scanned);
    } else if (shipped) {
        std::printf("Shader locations: from the shipped index (%zu shaders read)\n", found.size());
        SaveShaderLocations(locations_path, saved);
    }
    if (unreadable > 0) {
        std::printf("Shader locations: %zu of %zu shaders read; %u saved locations did not read back\n",
                    found.size(), wanted.size(), unreadable);
    }
    return found;
}

/// One stored pipeline key.
struct StoredPipeline {
    bool parsed = false;
    bool compute = false;
    bool renumbered = false; ///< a shipped list's key rewritten to this cache's variant numbers
    bool built = false;      ///< preloaded (the variant ship's pass over every key skips it)
    /// bbport (object motion twins): a G-buffer pipeline's motion twin (the motion attachment). Never preloaded: built
    /// by the preparation (step 5c), else loaded when first drawn (PipelineCache::BuildMotionTwin).
    bool twin = false;
    bool derived = false; ///< a twin the preparation derived from its G-buffer key (step 5c): saved once built
    GraphicsPipelineKey gkey{};
    GraphicsPipeline::SerializationSupport gsdata{};
    ComputePipelineKey ckey{};
    ComputePipeline::SerializationSupport csdata{};
    std::unique_ptr<GraphicsPipeline> gpipeline;
    std::unique_ptr<ComputePipeline> cpipeline;
};

} // namespace

void PipelineCache::StartWarmUp() {
    if (!EmulatorSettings.IsPipelineCacheEnabled()) {
        BbOverlay::SetPreparationFinished();
        return;
    }
    // BB_WARM_MODE=0: no preload (the pipelines compile as the game needs them).
    if (const char* mode = std::getenv("BB_WARM_MODE"); mode && mode[0] == '0') {
        BbOverlay::SetPreparationFinished();
        Storage::DataBase::Instance().FinishPreload();
        warm_done.store(true, std::memory_order_release);
        return;
    }
    Storage::DataBase::Instance().Open();
    warm_done.store(false, std::memory_order_release);
    warm_thread = std::thread([this] { WarmUpThread(); });
}

void PipelineCache::WaitWarm() {
    warm_done.wait(false, std::memory_order_acquire);
}

/// bbport (shader variant study, BB_SPEC_DUMP=<file>): every stored variant's specialization, one line each, grouped by
/// where each part comes from: the shader's own registers (props), the render pass (fs color buffers, z, samples),
/// the paired stage (fs inputs, vs outputs), the resources (buffers, images, samplers) and the mesh (vs attributes,
/// fetch layout). Reads cache metas of version 13 and 14. Offline analysis: scratchpad specstudy.py.
template <typename T>
static std::string HexOf(const T& value) {
    std::string out;
    const auto* bytes = reinterpret_cast<const u8*>(&value);
    for (size_t i = 0; i < sizeof(T); ++i) {
        out += fmt::format("{:02x}", bytes[i]);
    }
    return out;
}

static void DumpSpecs(Storage::DataBase& db, const char* path) {
    std::FILE* f = std::fopen(path, "w");
    if (!f) {
        return;
    }
    // BB_SPEC_DUMP_LINES=<file>: the same variants as BB_VARIANT_LIST lines.
    const char* lines_path = std::getenv("BB_SPEC_DUMP_LINES");
    std::FILE* lines = lines_path ? std::fopen(lines_path, "w") : nullptr;
    u32 count = 0;
    db.ForEachBlob(Storage::BlobType::ShaderMeta, [&](std::vector<u8>&& data) {
        // Version 11 (releases before 0.3.6.27) had no checksum of the binary (a u64 after the permutation
        // index); otherwise as 12.
        if (data.size() > 36 && data[0] == 11) {
            data.insert(data.begin() + 24, 8, u8{0});
            data[0] = 12;
        }
        // Version 12 stored Bindings without descriptor_set (its last member, after the 32-byte header).
        if (data.size() > 44 && data[0] == 12) {
            data.insert(data.begin() + 32 + 12, 4, u8{0});
            data[0] = 13;
        }
        Serialization::Archive ar{std::move(data)};
        Serialization::Reader r{ar};
        u32 version{}, binary_version{};
        r.Read(version);
        r.Read(binary_version);
        // 16 (Info::cs_split_eligible, in former padding) reads like 15; from 17 Info is written field by field.
        if (version < 13 || version > Serialization::ShaderMetaVersion) {
            return;
        }
        size_t perm_hash{}, perm_idx{};
        u64 checksum{};
        r.Read(perm_hash);
        r.Read(perm_idx);
        r.Read(checksum);
        Shader::StageSpecialization spec;
        spec.Deserialize(ar);
        Shader::Info info;
        if (version < 17) {
            info.DeserializeRaw(ar);
        } else {
            info.Deserialize(ar);
        }
        // The exact variant key (DropUnreadState) on what earlier versions stored: their Info has no step rate
        // record, so there only what the code alone leaves out is dropped.
        spec.DropUnreadState(info);
        u32 reads = 0;
        if (version >= 14) {
            u32 has_inputs{};
            r.Read(has_inputs);
            if (has_inputs) {
                std::array<u32, 16> user_data;
                std::vector<Shader::UdRead> ud_reads;
                r.Read(user_data.data(), sizeof(user_data));
                r.Read(ud_reads);
                reads = u32(ud_reads.size()) + 1;
            }
        }
        if (ar.Failed()) {
            return; // a damaged meta
        }
        const auto& rt = spec.runtime_info;
        std::string line = fmt::format("{:016x}\t{}\t{}\treads={}\tprops={}", info.pgm_hash, perm_idx,
                                       u32(info.hw_stage), reads, HexOf(rt.props));
        switch (info.hw_stage) {
        case Shader::HwStage::Fragment: {
            const auto& fs = rt.hw.fs;
            std::string cbs;
            for (const auto& cb : fs.color_buffers) {
                cbs += fmt::format("{}.{}.{}.{}.{}.{}|", u32(cb.data_format), u32(cb.num_format),
                                   u32(cb.num_conversion), u32(cb.export_format),
                                   u32(cb.blend_self_scale), HexOf(cb.swizzle));
            }
            std::string inputs;
            for (u32 i = 0; i < fs.num_inputs && i < fs.inputs.size(); ++i) {
                const auto& in = fs.inputs[i];
                inputs += fmt::format("{}.{}.{}.{}|", in.param_index, u32(in.is_default),
                                      u32(in.is_flat), in.default_value);
            }
            line += fmt::format("\tpass=cb:{}z:{},s:{},mrtz:{},dual:{},mv:{}\tlink=en:{},addr:{},in:{}",
                                cbs, u32(fs.z_export_format), fs.num_samples, fs.mrtz_mask,
                                u32(fs.dual_source_blending), u32(fs.motion_vectors),
                                HexOf(fs.en_flags), HexOf(fs.addr_flags), inputs);
            break;
        }
        case Shader::HwStage::Vertex: {
            const auto& vs = rt.hw.vs;
            line += fmt::format("\tpass=clip:{},ucp:{},mv:{},sq:{},neg:{}\tlink=out:{},{}\tstep={},{},{},{},{}",
                                u32(vs.clip_disable), vs.user_clip_plane_mask, u32(vs.motion_vectors),
                                vs.ui_squeeze_bits, u32(vs.emulate_depth_negative_one_to_one),
                                vs.num_outputs, HexOf(vs.outputs), rt.sw.vs.step_rate_0,
                                rt.sw.vs.step_rate_1, rt.sw.vs.vertex_sgpr_offset,
                                rt.sw.vs.instance_sgpr_offset, u32(rt.sw.vs.tess_emulated_primitive));
            break;
        }
        case Shader::HwStage::Compute: {
            const auto& cs = rt.hw.cs;
            line += fmt::format("\tdispatch=lds:{},wg:{}x{}x{},tg:{}{}{}", cs.shared_memory_size,
                                cs.workgroup_size[0], cs.workgroup_size[1], cs.workgroup_size[2],
                                u32(cs.tgid_enable[0]), u32(cs.tgid_enable[1]),
                                u32(cs.tgid_enable[2]));
            break;
        }
        default:
            line += "\tother=" + HexOf(rt.hw);
            break;
        }
        std::string bufs, imgs, samps, attribs;
        for (size_t i = 0; i < spec.buffers.size(); ++i) {
            const auto& b = spec.buffers[i];
            bufs += fmt::format("{}.{}.{}.{}.{}.{}.{}.{}|", u32(b.stride), u32(b.is_formatted),
                                b.is_formatted ? u32(b.data_format) : 0u,
                                b.is_formatted ? u32(b.num_format) : 0u, u32(b.swizzle_enable),
                                b.swizzle_enable ? u32(b.index_stride) : 0u,
                                b.swizzle_enable ? u32(b.element_size) : 0u, u32(b.coherent));
        }
        for (const auto& im : spec.images) {
            imgs += fmt::format("{}.{}.{}.{}.{}.{}.{}|", u32(im.type), u32(im.is_integer),
                                u32(im.is_storage), u32(im.is_cube), u32(im.is_srgb),
                                u32(im.num_conversion), im.num_bindings);
        }
        for (const auto& sm : spec.samplers) {
            samps += fmt::format("{}.{}|", u32(sm.force_unnormalized), u32(sm.force_degamma));
        }
        for (const auto& a : spec.vs_attribs) {
            attribs += fmt::format("{}.{}.{}|", a.divisor, u32(a.num_class), HexOf(a.dst_select));
        }
        std::string fetch;
        if (spec.fetch_shader_data) {
            for (const auto& a : spec.fetch_shader_data->attributes) {
                fetch += fmt::format("{}.{}.{}.{}|", a.num_elements, a.data_format, a.num_format,
                                     a.instance_data);
            }
        }
        // Where each image's descriptor is read from (flattened user data dword), for slot order.
        std::string imgloc;
        for (const auto& im : info.images) {
            imgloc += fmt::format("{}.{}|", u32(im.sharp_fetch.offsets[0]), u32(im.sharp_fetch.load_mask));
        }
        line += fmt::format("\tbits={}\tbuf={}\timg={}\tsamp={}\tattr={}\tfetch={}\timgloc={}\n",
                            spec.bitset.to_string().substr(96), bufs, imgs, samps, attribs, fetch,
                            imgloc);
        std::fputs(line.c_str(), f);
        if (lines) {
            std::fprintf(lines, "%s\n", VariantLine(info.pgm_hash, perm_idx, checksum, spec).c_str());
        }
        ++count;
    });
    std::fclose(f);
    if (lines) {
        std::fclose(lines);
    }
    std::printf("Spec dump: %u variants to %s\n", count, path);
}

/// bbport (shader variant list): the runtime info of a stage built by BuildRuntimeInfo from the stage registers in
/// front of its code in the game files, plus the per-draw state the files cannot give (taken from `draw`: color
/// buffers, input linkage, clip state, motion vectors, the software-stage part).
Shader::RuntimeInfo PipelineCache::RuntimeInfoFromRegisters(Shader::HwStage hw_stage,
                                                            Shader::SwStage sw_stage,
                                                            const std::vector<u32>& r,
                                                            const Shader::RuntimeInfo& draw) {
    static thread_local std::unique_ptr<AmdGpu::Regs> storage;
    if (!storage) {
        storage = std::make_unique<AmdGpu::Regs>();
    }
    auto& regs = *storage;
    std::memset(&regs, 0, sizeof(regs));
    PipelineSelection sel{};
    sel.regs = &regs;
    const auto set = [&](auto& field, size_t i) {
        if (i < r.size()) {
            std::memcpy(&field, &r[i], std::min(sizeof(field), sizeof(u32)));
        }
    };
    const auto settings = [&](auto& program) {
        if (r.size() >= 2) {
            std::memcpy(&program.settings, r.data(), std::min(sizeof(program.settings), 8ull));
        }
    };
    switch (hw_stage) {
    case Shader::HwStage::Fragment: {
        settings(regs.ps_program);
        set(regs.z_export_format, 2);
        set(regs.ps_input_ena, 4);
        set(regs.ps_input_addr, 5);
        regs.num_interp = r.size() > 6 ? (r[6] & 0x3f) : 0;
        set(regs.barycentric_control, 7);
        set(regs.depth_shader_control, 8);
        const auto& fs = draw.hw.fs;
        for (u32 i = 0; i < regs.num_interp && i < fs.inputs.size(); ++i) {
            regs.ps_inputs[i].input_offset = fs.inputs[i].param_index;
            regs.ps_inputs[i].use_default = fs.inputs[i].is_default;
            regs.ps_inputs[i].flat_shade = fs.inputs[i].is_flat;
            regs.ps_inputs[i].default_value = fs.inputs[i].default_value;
        }
        for (u32 i = 0; i < Shader::MaxColorBuffers; ++i) {
            sel.graphics_key.color_buffers[i] = fs.color_buffers[i];
        }
        sel.motion = fs.motion_vectors;
        break;
    }
    case Shader::HwStage::Vertex:
        settings(regs.vs_program);
        set(regs.vs_output_config, 2);
        set(regs.shader_pos_format, 3);
        set(regs.vs_output_control, 4);
        regs.clipper_control.user_clip_plane_enable = draw.hw.vs.user_clip_plane_mask;
        regs.clipper_control.clip_disable = draw.hw.vs.clip_disable;
        sel.motion = draw.hw.vs.motion_vectors;
        sel.ui_squeeze = draw.hw.vs.ui_squeeze_bits != 0;
        break;
    case Shader::HwStage::Compute:
        settings(regs.cs_program);
        if (r.size() >= 5) {
            regs.cs_program.num_thread_x.full = u16(r[2]);
            regs.cs_program.num_thread_y.full = u16(r[3]);
            regs.cs_program.num_thread_z.full = u16(r[4]);
        }
        sel.cs = &regs.cs_program;
        break;
    default:
        return draw;
    }
    auto info = BuildRuntimeInfo(sel, hw_stage, sw_stage);
    // Per draw: the software-stage part, and what the blend and clip state decide.
    info.sw = draw.sw;
    if (hw_stage == Shader::HwStage::Fragment) {
        info.hw.fs.dual_source_blending = draw.hw.fs.dual_source_blending;
        info.hw.fs.clip_distance_emulation = draw.hw.fs.clip_distance_emulation;
        info.hw.fs.num_samples = draw.hw.fs.num_samples;
    } else if (hw_stage == Shader::HwStage::Vertex) {
        info.hw.vs.emulate_depth_negative_one_to_one = draw.hw.vs.emulate_depth_negative_one_to_one;
        info.hw.vs.ui_squeeze_bits = draw.hw.vs.ui_squeeze_bits;
    }
    return info;
}

/// bbport (shader variant list): builds one listed variant from the game files and its line alone: the stage registers
/// give the runtime info (with the line's per-draw state), the resources' descriptors are made from the line's
/// specializations (images by slot for a predicted line), the vertex attributes' as replayed reads. Returns the module
/// (null on failure, `info` then empty), its binary, its Info and the specialization the game would compute for it.
vk::ShaderModule PipelineCache::BuildListedVariant(const ListedVariant& v, std::span<const u32> program_code,
                                                   const std::vector<u32>& registers, std::vector<u32>& spv,
                                                   std::unique_ptr<Shader::Info>& info_out,
                                                   Shader::StageSpecialization& spec_out,
                                                   Shader::Backend::Bindings* binding_end) {
    static const std::vector<Shader::UdRead> no_reads;
    static const std::vector<u32> no_flat;
    static thread_local Shader::Pools list_pools;
    const auto& draw = v.spec.runtime_info;
    // BB_VARIANT_TRACE=<file>: "start"/"done" per variant, flushed, to find one that brings the process down.
    static std::FILE* trace = [] {
        const char* path = std::getenv("BB_VARIANT_TRACE");
        return path ? std::fopen(path, "w") : nullptr;
    }();
    static std::mutex trace_mutex;
    const auto trace_line = [&](const char* what) {
        if (trace) {
            std::scoped_lock lk{trace_mutex};
            std::fprintf(trace, "%s %016llx %u %zu\n", what, (unsigned long long)v.hash, u32(draw.hw_stage),
                         v.perm);
            std::fflush(trace);
        }
    };
    trace_line("start");
    // A line whose stage is not the shader's own (its binary info's type) is refused: translating a shader as another
    // stage can bring the process down.
    {
        std::scoped_lock lk{g_shader_types_mutex};
        const auto it = g_shader_types.find(v.hash);
        if (it == g_shader_types.end() || it->second != ShaderTypeOf(draw.hw_stage)) {
            trace_line("wrong-stage");
            info_out.reset();
            return {};
        }
    }
    auto runtime_info = RuntimeInfoFromRegisters(draw.hw_stage, draw.sw_stage, registers, draw);
    static const std::array<u32, Shader::ShaderParams::NumShaderUserData> no_user_data{};
    const Shader::ShaderParams params{
        .user_data = std::span<const u32, Shader::ShaderParams::NumShaderUserData>{no_user_data},
        .code = program_code,
        .hash = v.hash,
    };
    const auto device = instance.GetDevice();
    Shader::StageSpecialization spec = v.spec;
    sigjmp_buf recover;
    if (sigsetjmp(recover, 0)) {
        runtime_fault_recover = nullptr;
        Shader::t_translation_replay = nullptr;
        Shader::t_sharp_override = nullptr;
        info_out.reset();
        return {};
    }
    runtime_fault_recover = &recover;
    // A first translation with given descriptors says what the shader reads and writes, and from where.
    const auto probe_translate = [&](const Shader::StageSpecialization& with) {
        const auto descriptors = MakeSharpOverride(with);
        const Shader::TranslationReplay probe_replay{&no_flat, &no_reads, &v.spec.fetch_shader_data};
        auto probe_info = std::make_unique<Shader::Info>(draw.hw_stage, draw.sw_stage, params);
        auto probe_runtime = runtime_info;
        auto probe_binding = v.spec.start;
        std::vector<u32> probe_spv;
        Shader::t_translation_replay = &probe_replay;
        Shader::t_sharp_override = &descriptors;
        const auto probe_module = TranslateModule(*probe_info, probe_runtime, program_code, v.perm, probe_binding,
                                                  list_pools, probe_spv);
        Shader::t_sharp_override = nullptr;
        Shader::t_translation_replay = nullptr;
        if (probe_module) {
            device.destroyShaderModule(probe_module);
        }
        return probe_info;
    };
    // A predicted line gives its images by descriptor slot: plain images first say where each of the shader's images
    // is read from; ranked by that, they take the slot setups.
    if (v.by_slot) {
        Shader::StageSpecialization plain;
        plain.images.resize(Shader::NUM_IMAGES);
        plain.bitset.set();
        const auto probe_info = probe_translate(plain);
        std::vector<size_t> order(probe_info->images.size());
        for (size_t k = 0; k < order.size(); ++k) {
            order[k] = k;
        }
        std::ranges::sort(order, {}, [&](size_t k) { return probe_info->images[k].sharp_fetch.offsets[0]; });
        spec.images.assign(probe_info->images.size(), {});
        for (size_t rank = 0; rank < order.size() && rank < v.slot_images.size(); ++rank) {
            spec.images[order[rank]] = v.slot_images[rank];
        }
        spec.buffers.clear();
        spec.bitset.reset();
        for (size_t k = 0; k < spec.images.size(); ++k) {
            spec.bitset.set(k);
        }
    }
    // BB_VARIANT_COHERENT=written (lines of caches from before BufferSpecialization::coherent): a compute shader's
    // buffers are taken as coherent (memory type 3) exactly when it writes them.
    static const bool coherent_from_writes = [] {
        const char* env = std::getenv("BB_VARIANT_COHERENT");
        return env && std::string_view{env} == "written";
    }();
    if (coherent_from_writes && draw.hw_stage == Shader::HwStage::Compute && !spec.buffers.empty()) {
        const auto probe_info = probe_translate(spec);
        for (size_t k = 0; k < spec.buffers.size() && k < probe_info->buffers.size(); ++k) {
            spec.buffers[k].coherent = probe_info->buffers[k].is_written;
        }
    }
    const auto overrides = MakeSharpOverride(spec);
    // The vertex attributes' descriptors are read through a user-data table pointer: made from the attribute
    // specializations (number class, swizzle) as the reads of a replay.
    std::vector<Shader::UdRead> attribute_reads;
    if (v.spec.fetch_shader_data) {
        const auto& attributes = v.spec.fetch_shader_data->attributes;
        for (size_t a = 0; a < attributes.size() && a < v.spec.vs_attribs.size(); ++a) {
            const auto& s = v.spec.vs_attribs[a];
            AmdGpu::Buffer buffer{};
            buffer.base_address = 0x100000;
            buffer.num_records = 0x10000;
            buffer.stride = 16;
            buffer.data_format = u32(AmdGpu::DataFormat::Format32_32_32_32);
            buffer.num_format = u32(s.num_class == AmdGpu::NumberClass::Sint   ? AmdGpu::NumberFormat::Sint
                                    : s.num_class == AmdGpu::NumberClass::Uint ? AmdGpu::NumberFormat::Uint
                                                                                 : AmdGpu::NumberFormat::Float);
            buffer.dst_sel_x = u32(s.dst_select.r);
            buffer.dst_sel_y = u32(s.dst_select.g);
            buffer.dst_sel_z = u32(s.dst_select.b);
            buffer.dst_sel_w = u32(s.dst_select.a);
            Shader::UdRead read{attributes[a].sgpr_base, attributes[a].dword_offset, u32(sizeof(buffer)), {}};
            std::memcpy(read.data.data(), &buffer, sizeof(buffer));
            attribute_reads.push_back(read);
        }
    }
    const Shader::TranslationReplay replay{&no_flat, &attribute_reads, &v.spec.fetch_shader_data};
    auto info = std::make_unique<Shader::Info>(draw.hw_stage, draw.sw_stage, params);
    auto binding = v.spec.start;
    Shader::t_translation_replay = &replay;
    Shader::t_sharp_override = &overrides;
    const auto module = TranslateModule(*info, runtime_info, program_code, v.perm, binding, list_pools, spv);
    if (binding_end) {
        *binding_end = binding;
    }
    // The specialization the game computes for this variant, from the same descriptors.
    info->RefreshFlatBuf();
    spec_out = Shader::StageSpecialization(*info, runtime_info, profile, v.spec.start);
    Shader::t_sharp_override = nullptr;
    Shader::t_translation_replay = nullptr;
    runtime_fault_recover = nullptr;
    trace_line("done");
    info_out = std::move(info);
    return module;
}

/// Listed variants in two rounds: those whose bindings start where a listed pixel shader's end (startps=) are built
/// after the others, with that start (lines whose pixel shader did not build are left out). `build(i, end)` builds
/// listed[i], sets its end bindings and says whether it built.
/// One listed variant built; an exception (the translator throws on what it cannot handle) only drops that variant.
template <typename Fn>
static bool BuildGuarded(Fn& build, size_t i, Shader::Backend::Bindings& end, const ListedVariant& v) {
    try {
        return build(i, end);
    } catch (const std::exception& e) {
        std::printf("Variant list: %016llx (hw %u) not built: %s\n", (unsigned long long)v.hash,
                    u32(v.spec.runtime_info.hw_stage), e.what());
    } catch (...) {
        std::printf("Variant list: %016llx (hw %u) not built: exception\n", (unsigned long long)v.hash,
                    u32(v.spec.runtime_info.hw_stage));
    }
    Shader::t_sharp_override = nullptr;
    Shader::t_translation_replay = nullptr;
    runtime_fault_recover = nullptr;
    return false;
}

template <typename Fn>
static void ForListedVariants(std::vector<ListedVariant>& listed, u32 threads, Fn&& build) {
    std::vector<size_t> first, second;
    for (size_t i = 0; i < listed.size(); ++i) {
        (listed[i].start_from_ps ? second : first).push_back(i);
    }
    std::mutex ends_mutex;
    std::map<std::pair<u64, size_t>, Shader::Backend::Bindings> ends;
    ParallelFor(first.size(), threads, [&](size_t j) {
        const auto& v = listed[first[j]];
        Shader::Backend::Bindings end{};
        if (BuildGuarded(build, first[j], end, v) && v.spec.runtime_info.hw_stage == Shader::HwStage::Fragment) {
            std::scoped_lock lk{ends_mutex};
            ends[{v.hash, v.perm}] = end;
        }
    });
    std::vector<size_t> ready;
    for (const size_t i : second) {
        if (const auto it = ends.find({listed[i].start_ps_hash, listed[i].start_ps_perm}); it != ends.end()) {
            listed[i].spec.start = it->second;
            ready.push_back(i);
        }
    }
    ParallelFor(ready.size(), threads, [&](size_t j) {
        Shader::Backend::Bindings end{};
        BuildGuarded(build, ready[j], end, listed[ready[j]]);
    });
}

void PipelineCache::WarmUpThread() {
    Common::SetCurrentThreadName("bb:PipelineWarm");
    BbThreads::MakeBelowNormal();
    auto& db = Storage::DataBase::Instance();
    // The driver's cache data is saved after the preload when the driver compiled any pipeline in it meanwhile (the end).
    const u64 driver_cache_misses_at_start = PipelineBinaries::DriverCacheMisses();
    // Every compile (the binaries' capture path too): what tells a cold driver cache (step 5c's twins).
    const u64 compiles_at_start = PipelineBinaries::Compiles();
    // bbport (pack cache): the first start after the update moves an earlier build's folder cache (one file per blob)
    // into the pack, before anything reads the cache or its prepared markers (the move ties them to the pack). On a PC
    // where each file is slow to open (an antivirus) that takes as long as that build's starts did, once: it shows on
    // the preparation page (files moved, time left) and the launcher's bar, as the scan of the game files does.
    // Before the preload's clock starts (t0): its phase times leave the move out.
    {
        const char* prepare_only_env = std::getenv("BB_PREPARE_ONLY");
        const bool page = db.FolderCacheToMove() > 0 && !(prepare_only_env && prepare_only_env[0] == '1');
        if (page) {
            BbOverlay::SetPreparationScreen(true);
        }
        // What this build stores: the marker's version words (as prepared_stamp ends), a meta's two version fields,
        // a key's version field, the profile.
        Storage::DataBase::CacheVersions versions;
        versions.marker_words = "cache " + std::to_string(Serialization::ShaderBinaryVersion) + "." +
                                std::to_string(Serialization::ShaderMetaVersion) + "." +
                                std::to_string(Serialization::PipelineKeyVersion);
        versions.current = [this](Storage::BlobType type, const std::vector<u8>& data) {
            u32 head[2]{};
            std::memcpy(head, data.data(), std::min(data.size(), sizeof(head)));
            switch (type) {
            case Storage::BlobType::ShaderMeta:
                return data.size() >= 8 && head[0] == Serialization::ShaderMetaVersion &&
                       head[1] == Serialization::TranslatedBinaryVersion();
            case Storage::BlobType::PipelineKey:
                return data.size() >= 4 && head[0] == Serialization::PipelineKeyVersion;
            case Storage::BlobType::ShaderProfile:
                return data.size() == sizeof(profile) && std::memcmp(data.data(), &profile, sizeof(profile)) == 0;
            default:
                return true;
            }
        };
        db.MoveFolderCache(versions, [](u32 done, u32 total) { BbOverlay::SetMoveProgress(done, total); });
        if (page) {
            BbOverlay::SetPreparationScreen(false);
        }
    }

    const auto t0 = std::chrono::steady_clock::now();
    const auto elapsed_ms = [&] {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0)
            .count();
    };

    if (const char* dump = std::getenv("BB_SPEC_DUMP")) {
        DumpSpecs(db, dump);
    }
    // Check if cache is compatible. Before the prepared marker is read: a cache made new here (another graphics card
    // or driver profile) has a new pack id and none of its markers, so it is prepared on the page like any other
    // unprepared cache (the marker read before the clear said "prepared": it was prepared behind the game).
    std::vector<u8> profile_data{};
    db.Load(Storage::BlobType::ShaderProfile, "profile", profile_data);
    const auto write_profile = [&] {
        profile_data.resize(sizeof(profile));
        std::memcpy(profile_data.data(), &profile, sizeof(profile));
        db.Save(Storage::BlobType::ShaderProfile, "profile", std::move(profile_data));
    };
    bool compatible = true;
    if (profile_data.empty()) {
        db.FinishPreload();
        write_profile();
        compatible = false;
    } else {
        if (profile_data.size() != sizeof(Shader::Profile)) {
            LOG_WARNING(Render, "Pipeline cache profile has unexpected size ({} != {})",
                        profile_data.size(), sizeof(Shader::Profile));
        }
        Shader::Profile cached_profile{};
        if (profile_data.size() == sizeof(Shader::Profile)) {
            std::memcpy(&cached_profile, profile_data.data(), sizeof(cached_profile));
        }
        // bbport (BB_KEY_DUMP): a player's cache comes from another GPU or build; its keys are only read out as text,
        // so it is kept instead of rebuilt.
        static const bool key_dump = std::getenv("BB_KEY_DUMP") != nullptr;
        if (key_dump && (profile_data.size() != sizeof(Shader::Profile) || cached_profile != profile)) {
            std::printf("Pipeline cache: from another GPU or build; kept for BB_KEY_DUMP\n");
        } else if (profile_data.size() != sizeof(Shader::Profile) || cached_profile != profile) {
            // bbport: upstream closed the cache for the session here, so it was never rewritten
            // and every later session compiled every shader again (stutters on each new area).
            // Start a fresh cache for this build and GPU instead.
            LOG_WARNING(Render,
                        "Pipeline cache isn't compatible with current system: rebuilding it");
            db.Clear();
            // The pipeline binaries' tag went with it (AMD): saved again, or the next start drops every binary
            // saved from now on as another driver's.
            PipelineBinaries::CacheCleared();
            db.FinishPreload();
            write_profile();
            compatible = false;
        }
    }

    // bbport: the full-screen preparation page before the game starts (BbOverlay::SetPreparationScreen): on for a
    // first launch with a variant list (no matching "prepared_<list>" marker in the cache yet: a changed list, as an
    // update brings, is prepared again), BB_PREP_SCREEN=1/0 forces it. It is turned off however this thread ends
    // (the game's flips wait while it is on).
    const char* ship_list = std::getenv("BB_VARIANT_SHIP");
    std::filesystem::path prepared_marker;
    std::string prepared_stamp;
    if (ship_list) {
        std::error_code ec;
        const std::filesystem::path list_path{ship_list};
        // bbport (pack cache): this build's own marker file (other builds' "prepared_<list>" are left alone).
        prepared_marker = db.MarkerPath(list_path.stem().string());
        prepared_stamp = std::to_string(std::filesystem::file_size(list_path, ec));
        // The jitter in the vertex shaders (non-NVIDIA, runtime_info.h ClipJitter) changes every vertex pipeline:
        // a cache prepared without it is prepared again once.
        if (Shader::ClipJitter::enabled) {
            prepared_stamp += " clip-jitter " + std::to_string(Shader::ClipJitter::Version);
        }
        // A new shader cache version makes every stored shader or pipeline key unusable: a cache prepared with
        // another version is prepared again once, on the page, instead of behind the game.
        prepared_stamp += " cache " + std::to_string(Serialization::ShaderBinaryVersion) + "." +
                          std::to_string(Serialization::ShaderMetaVersion) + "." +
                          std::to_string(Serialization::PipelineKeyVersion);
    }
    // bbport (object motion twins, step 5c): a preparation with the object motion buffers (Object motion: on, the
    // default with an upscaler) also prepares the G-buffer pipelines' motion twins, whether the characters' vectors
    // are on or not, and its marker says so (" motion-twins 1", after the cache versions: the launcher reads the words
    // up to "cache <versions>"). With the object motion buffers a cache counts as prepared only with that marker,
    // whether the vectors are on or not: one prepared without the twins (an earlier test build of this cache version,
    // or a preparation without object motion) is prepared again once, on the page, where only the twins are new. A
    // start without the buffers (no upscaler, Object motion off) takes either marker; it can draw no twin.
    const bool twins_possible = ship_list && Shader::MotionVectors::positions_address != 0;
    // The marker as it is: prepared for this list, these cache versions and this pack (`marker_ok`), with the twins
    // (`marker_twins`) or without.
    bool marker_ok = false, marker_twins = false;
    if (ship_list) {
        std::ifstream marker{prepared_marker};
        std::string stamp, pack_line, identity;
        const std::string pack_id = db.PackIdText();
        if (std::getline(marker, stamp) && std::getline(marker, pack_line) && !pack_id.empty() &&
            pack_line == "pack " + pack_id && std::getline(marker, identity) &&
            identity == Storage::DataBase::MarkerIdentity) {
            marker_twins = stamp == prepared_stamp + MotionTwinsStamp;
            marker_ok = marker_twins || stamp == prepared_stamp || stamp == prepared_stamp + MotionTwinsStampAll;
        }
    }
    // BB_PREPARE_ONLY=1 (the launcher's Prepare shaders button): no window and no game, the progress goes to the
    // launcher (PrepareShadersWithoutWindow); preparation runs at full speed as on the page.
    const bool prepare_only = [] {
        const char* env = std::getenv("BB_PREPARE_ONLY");
        return env && env[0] == '1';
    }();
    const bool prep_screen = [&] {
        if (prepare_only) {
            return false;
        }
        if (const char* env = std::getenv("BB_PREP_SCREEN")) {
            return env[0] == '1';
        }
        if (!ship_list) {
            return false;
        }
        // bbport (pack cache): the marker counts only for the pack it was written against (its second line, "pack
        // <id>"): a cleared pack, or one that lost records to damage, has a new id, so it is prepared again. Its third
        // line is this port's identity. With the object motion buffers it must name the motion twins too.
        return !marker_ok || (twins_possible && !marker_twins);
    }();
    // bbport: a benchmark run (BB_BENCHMARK) measures a prepared cache only: one that would be prepared now (on the
    // page or behind the game) ends it with its exit code (bbport_benchmark.h).
    if (!prepare_only) {
        BbBench::CheckShadersPrepared(ship_list && marker_ok && !(twins_possible && !marker_twins),
                                      !ship_list   ? "the port has no shader list for this release"
                                      : !marker_ok ? "the cache was never prepared for this list, this pack or "
                                                     "these cache versions"
                                                   : "the cache was prepared without the object motion shaders");
    }
    const bool full_preparation = prep_screen || prepare_only;
    // Step 5c runs on a full preparation (the vectors on or off) and whenever the marker lacks the twins (on the page;
    // BB_PREP_SCREEN=0: behind the game). An ordinary start of a prepared cache never builds or waits for a twin.
    const bool prepare_twins = twins_possible && (full_preparation || !marker_twins);
    bool twins_prepared = marker_twins; // the marker written at the end names the twins
    struct PrepScreenOff {
        ~PrepScreenOff() {
            BbOverlay::SetPreparationScreen(false);
            BbOverlay::SetPreparationFinished();
        }
    } prep_screen_off;
    if (prep_screen) {
        BbOverlay::SetPreparationScreen(true);
        BbOverlay::SetPreparationSaves(ship_list != nullptr && PageSavesShaders());
    }

    // A new (or rebuilt) cache has nothing to load; with a variant list there is still everything to prepare (a new
    // player's first start, or Prepare after Clear shader cache, used to end here unprepared).
    if (!compatible && !ship_list) {
        warm_done.store(true, std::memory_order_release);
        warm_done.notify_all();
        return;
    }

    u32 threads = std::clamp<u32>(BbThreads::Available() > 2 ? BbThreads::Available() - 2 : 1, 1, 16);
    // While the preparation page shows, the game runs behind it (title, music): half the hardware threads, so its
    // audio keeps up (with 14 of 16 the music stuttered). The experiments BB_PREP_AUDIO=mute / pause (runtime_audio.c)
    // silence or hold the game's sound and take all but two. Without a window (BB_PREPARE_ONLY) nothing else runs: all
    // but two.
    // The game's threads wait for the page by default (runtime_freeze_guest; BB_PREP_FREEZE=0: they run): all but two too.
    static const bool prep_audible = [] {
        const char* env = std::getenv("BB_PREP_AUDIO");
        const char* freeze = std::getenv("BB_PREP_FREEZE");
        return !(env && (env[0] == 'm' || env[0] == 'p')) && freeze && freeze[0] == '0';
    }();
    if (prep_screen && prep_audible) {
        threads = std::max<u32>(1, BbThreads::Available() / 2);
    }
    if (const char* env = std::getenv("BB_WARM_THREADS")) { // 1 = the old serial load, for timing
        threads = std::clamp<u32>(static_cast<u32>(std::atoi(env)), 1, 64);
    }
    const auto device = instance.GetDevice();

    // 1. The stored pipeline keys.
    const auto names = db.ListBlobNames(Storage::BlobType::PipelineKey);
    std::vector<StoredPipeline> stored(names.size());
    ParallelFor(stored.size(), threads, [&](size_t i) {
        std::vector<u8> data;
        db.Load(Storage::BlobType::PipelineKey, names[i], data);
        if (data.empty()) {
            return;
        }
        const size_t data_size = data.size();
        Serialization::Archive ar{std::move(data)};
        Serialization::Reader pldata{ar};
        u32 version{};
        pldata.Read(version);
        // bbport (variant list prototype, BB_VARIANT_SHIP): keys of version 6 lack GraphicsPipelineKey::split_sets
        // (4 bytes, and 4 of padding at the end: 8 bytes shorter). A graphics key of another size is skipped.
        constexpr size_t v6_key_size = sizeof(GraphicsPipelineKey) - 8;
        const bool v6 = version == 6 && (std::getenv("BB_VARIANT_SHIP") || std::getenv("BB_KEY_DUMP"));
        if (version != Serialization::PipelineKeyVersion && !v6) {
            // A key of an older cache layout can never load again: drop it.
            db.Remove(Storage::BlobType::PipelineKey, names[i]);
            return;
        }
        u32 is_compute{};
        pldata.Read(is_compute);
        auto& entry = stored[i];
        entry.compute = is_compute != 0;
        if (entry.compute) {
            entry.ckey.Deserialize(ar);
            entry.csdata.Deserialize(ar);
        } else if (v6) {
            // The whole record must be a current one less those 8 bytes.
            static const size_t v7_size = [] {
                Serialization::Archive probe;
                Serialization::Writer w{probe};
                w.Write(u32{0});
                w.Write(u32{0});
                GraphicsPipelineKey key{};
                key.Serialize(probe);
                GraphicsPipeline::SerializationSupport support{};
                support.Serialize(probe);
                return probe.TakeOff().size();
            }();
            if (data_size + 8 != v7_size) {
                return;
            }
            std::vector<u8> raw(v6_key_size);
            pldata.Read(raw.data(), raw.size());
            constexpr size_t at = offsetof(GraphicsPipelineKey, split_sets);
            auto* key = reinterpret_cast<u8*>(&entry.gkey);
            std::memcpy(key, raw.data(), at);
            std::memset(key + at, 0, sizeof(u32));
            std::memcpy(key + at + sizeof(u32), raw.data() + at, raw.size() - at);
            std::memset(key + at + sizeof(u32) + (raw.size() - at), 0,
                        sizeof(GraphicsPipelineKey) - (at + sizeof(u32) + (raw.size() - at)));
            entry.gsdata.Deserialize(ar);
        } else {
            entry.gkey.Deserialize(ar);
            entry.gsdata.Deserialize(ar);
        }
        if (ar.Failed()) {
            // Shorter than a key (Serialization::Archive::Failed): it can never load, dropped as an old layout is.
            db.Remove(Storage::BlobType::PipelineKey, names[i]);
            return;
        }
        entry.parsed = true;
    });
    const double t_keys = elapsed_ms();
    // bbport (shader variant list, BB_KEY_DUMP=<file>): every stored graphics pipeline key, one line, fields named:
    // what a pipeline adds to its shaders (for predicting pipelines from the game's data).
    if (const char* dump = std::getenv("BB_KEY_DUMP")) {
        if (std::FILE* f = std::fopen(dump, "w")) {
            u32 n = 0;
            for (const auto& entry : stored) {
                if (!entry.parsed || entry.compute) {
                    continue;
                }
                const auto& k = entry.gkey;
                std::string line = "stages=";
                for (const auto h : k.stage_hashes) {
                    line += fmt::format("{:x},", h);
                }
                line += "\tvfmt=";
                for (const auto fmt_ : k.vertex_buffer_formats) {
                    if (fmt_ != vk::Format::eUndefined) {
                        line += fmt::format("{},", u32(fmt_));
                    }
                }
                line += fmt::format("\tncb={}\tcb={}\tblend={}\twmask=", k.num_color_attachments,
                                    HexList(k.color_buffers), HexList(k.blend_controls));
                for (const auto m : k.write_masks) {
                    line += fmt::format("{:x},", u32(m));
                }
                line += fmt::format("\tcbmask={}\tlogic={}\tsamples={}.{}\tcsamples={}\tmrt={:x}\tmv={}\tsq={:x}"
                                    "\tz={}\tstencil={}\tdclamp={}\tprim={}\tpoly={}\tclip={}\tprov={}\tdclip={}"
                                    "\tpcp={}\tsplit={}\tss={}\tnva={}",
                                    HexBytes(&k.cb_shader_mask, sizeof(k.cb_shader_mask)), u32(k.logic_op),
                                    k.num_samples, k.depth_samples, HexList(k.color_samples), k.mrt_mask,
                                    k.motion_vectors, k.ui_squeeze, u32(k.z_format), u32(k.stencil_format),
                                    u32(k.depth_clamp_enable), u32(k.prim_type), u32(k.polygon_mode),
                                    u32(k.clip_space), u32(k.provoking_vtx_last), u32(k.depth_clip_enable),
                                    k.patch_control_points, k.split_sets,
                                    u32(entry.gsdata.multisampling.sampleShadingEnable),
                                    entry.gsdata.vertex_attributes.size());
                // Rect and quad lists: the helper tessellation shaders the port made for the draw's fragment inputs
                // (our own SPIR-V; a text key cannot rebuild them).
                if (!entry.gsdata.tcs.empty()) {
                    line += "\ttcs=" + HexBytes(entry.gsdata.tcs.data(), entry.gsdata.tcs.size() * sizeof(u32));
                }
                if (!entry.gsdata.tes.empty()) {
                    line += "\ttes=" + HexBytes(entry.gsdata.tes.data(), entry.gsdata.tes.size() * sizeof(u32));
                }
                line += '\n';
                std::fputs(line.c_str(), f);
                ++n;
            }
            std::fclose(f);
            std::printf("Key dump: %u graphics pipeline keys to %s\n", n, dump);
        }
    }

    // bbport (variant list prototype, BB_KEY_LIST=<file>): graphics pipeline keys given as text lines in the
    // BB_KEY_DUMP format (recorded, or predicted from the game's pass records), added to the stored ones. The
    // vertex input is dynamic state, so a key and the fragment shader's sample shading (ss) are the whole pipeline.
    if (const char* list = std::getenv("BB_KEY_LIST"); list && !instance.IsVertexInputDynamicState()) {
        std::printf("Key list: ignored (vertex input is not dynamic state on this device)\n");
    } else if (list) {
        std::ifstream in{list};
        std::unordered_set<GraphicsPipelineKey> have;
        for (const auto& entry : stored) {
            if (entry.parsed && !entry.compute) {
                have.insert(entry.gkey);
            }
        }
        // "a,b,c," or "a|b|c|" split into items
        const auto items = [](std::string_view text, char sep) {
            std::vector<std::string_view> out;
            for (size_t pos = 0; pos < text.size();) {
                size_t end = text.find(sep, pos);
                if (end == std::string_view::npos) {
                    end = text.size();
                }
                out.push_back(text.substr(pos, end - pos));
                pos = end + 1;
            }
            return out;
        };
        u32 added = 0, known = 0, bad = 0, helpers = 0;
        const auto counts = instance.GetColorSampleCounts() & instance.GetDepthSampleCounts();
        for (std::string line; std::getline(in, line);) {
            std::unordered_map<std::string_view, std::string_view> f;
            for (const auto field : items(line, '\t')) {
                if (const size_t eq = field.find('='); eq != std::string_view::npos) {
                    f[field.substr(0, eq)] = field.substr(eq + 1);
                }
            }
            const auto num = [&](std::string_view name, int base = 10) -> u64 {
                const auto it = f.find(name);
                return it == f.end() || it->second.empty()
                           ? 0
                           : std::stoull(std::string{it->second}, nullptr, base);
            };
            StoredPipeline entry{};
            auto& k = entry.gkey;
            bool ok = f.contains("stages") && f.contains("cb") && f.contains("blend") && f.contains("cbmask");
            try {
                const auto stages = items(f["stages"], ',');
                for (size_t i = 0; ok && i < stages.size() && i < k.stage_hashes.size(); ++i) {
                    k.stage_hashes[i] = std::stoull(std::string{stages[i]}, nullptr, 16);
                }
                const auto vfmt = items(f["vfmt"], ',');
                for (size_t i = 0; i < vfmt.size() && i < k.vertex_buffer_formats.size(); ++i) {
                    k.vertex_buffer_formats[i] = vk::Format(std::stoul(std::string{vfmt[i]}));
                }
                const auto bytes_list = [&](std::string_view name, auto& arr) {
                    const auto v = items(f[name], '|');
                    for (size_t i = 0; i < v.size() && i < arr.size(); ++i) {
                        ok = ok && UnhexBytes(v[i], &arr[i], sizeof(arr[i]));
                    }
                };
                bytes_list("cb", k.color_buffers);
                bytes_list("blend", k.blend_controls);
                bytes_list("csamples", k.color_samples);
                const auto wm = items(f["wmask"], ',');
                for (size_t i = 0; i < wm.size() && i < k.write_masks.size(); ++i) {
                    k.write_masks[i] =
                        vk::ColorComponentFlags(u32(std::stoul(std::string{wm[i]}, nullptr, 16)));
                }
                ok = ok && UnhexBytes(f["cbmask"], &k.cb_shader_mask, sizeof(k.cb_shader_mask));
                k.num_color_attachments = u32(num("ncb"));
                k.logic_op = AmdGpu::ColorControl::LogicOp(num("logic"));
                const auto samples = items(f["samples"], '.');
                k.num_samples = samples.size() > 0 ? u8(std::stoul(std::string{samples[0]})) : 1;
                k.depth_samples = samples.size() > 1 ? u8(std::stoul(std::string{samples[1]})) : 1;
                k.mrt_mask = u32(num("mrt", 16));
                k.motion_vectors = u32(num("mv"));
                k.ui_squeeze = u32(num("sq", 16));
                k.patch_control_points = u32(num("pcp"));
                k.split_sets = u32(num("split"));
                k.z_format = AmdGpu::DepthBuffer::ZFormat(num("z"));
                k.stencil_format = AmdGpu::DepthBuffer::StencilFormat(num("stencil"));
                k.depth_clamp_enable = u32(num("dclamp"));
                k.prim_type = AmdGpu::PrimitiveType(num("prim"));
                k.polygon_mode = AmdGpu::PolygonMode(num("poly"));
                k.clip_space = AmdGpu::ClipSpace(num("clip"));
                k.provoking_vtx_last = AmdGpu::ProvokingVtxLast(num("prov"));
                k.depth_clip_enable = u32(num("dclip"));
                entry.gsdata.multisampling = vk::PipelineMultisampleStateCreateInfo{
                    .rasterizationSamples = LiverpoolToVK::NumSamples(k.num_samples, counts),
                    .sampleShadingEnable = num("ss") != 0,
                };
                ok = ok && num("nva") == 0;
                // The helper tessellation shaders of a rect or quad list (tcs=, tes=: SPIR-V words in hex).
                const auto words = [&](std::string_view name, std::vector<u32>& out) {
                    const auto it = f.find(name);
                    if (it == f.end() || it->second.size() % 8 != 0) {
                        return;
                    }
                    out.resize(it->second.size() / 8);
                    ok = ok && UnhexBytes(it->second, out.data(), out.size() * sizeof(u32));
                };
                words("tcs", entry.gsdata.tcs);
                words("tes", entry.gsdata.tes);
            } catch (const std::exception&) {
                ok = false;
            }
            if (!ok) {
                ++bad;
                continue;
            }
            // Rect and quad lists draw through helper tessellation shaders made for the draw's fragment inputs: without
            // them in the line (keys dumped before tcs=/tes=) the helpers would be empty and the driver refuses them. The
            // game builds those pipelines itself at first use.
            if ((k.prim_type == AmdGpu::PrimitiveType::RectList || k.prim_type == AmdGpu::PrimitiveType::QuadList) &&
                (entry.gsdata.tcs.empty() || entry.gsdata.tes.empty())) {
                ++helpers;
                continue;
            }
            if (!have.insert(k).second) {
                ++known;
                continue;
            }
            entry.parsed = true;
            stored.push_back(std::move(entry));
            ++added;
        }
        std::printf("Key list: %u keys added, %u already stored, %u unreadable, %u rect/quad lists left to the game (%s)\n",
                    added, known, bad, helpers, list);
    }
    // bbport (BB_COMPUTE_LIST=<file>): compute pipeline keys, one hex value per line (what the c_<key>.key files hold:
    // the compute shader's hash combined with its permutation), added to the stored ones. A new cache has none: the
    // game's compute pipelines were built on the drawing thread at first use.
    if (const char* list = std::getenv("BB_COMPUTE_LIST")) {
        std::unordered_set<u64> have;
        for (const auto& entry : stored) {
            if (entry.parsed && entry.compute) {
                have.insert(entry.ckey.value);
            }
        }
        std::ifstream in{list};
        u32 added = 0, known = 0;
        for (std::string line; std::getline(in, line);) {
            u64 value = 0;
            try {
                value = std::stoull(line, nullptr, 16);
            } catch (const std::exception&) {
                continue;
            }
            if (!have.insert(value).second) {
                ++known;
                continue;
            }
            auto& entry = stored.emplace_back();
            entry.compute = true;
            entry.ckey.value = value;
            entry.parsed = true;
            ++added;
        }
        std::printf("Compute list: %u keys added, %u already stored (%s)\n", added, known, list);
    }

    // bbport (object motion twins): the stored twins wait (step 5c, or their first draw).
    u32 stored_twins = 0;
    for (auto& entry : stored) {
        entry.twin = entry.parsed && !entry.compute && entry.gkey.motion_vectors;
        stored_twins += entry.twin;
    }

    // 2. The shader permutations those keys name, loaded once each.
    std::vector<u64> stage_hashes;
    for (const auto& entry : stored) {
        if (!entry.parsed) {
            continue;
        }
        if (entry.compute) {
            stage_hashes.push_back(entry.ckey.value);
        } else {
            for (const auto hash : entry.gkey.stage_hashes) {
                if (hash) {
                    stage_hashes.push_back(hash);
                }
            }
        }
    }
    // bbport: with a variant list, every shader the cache holds too, not only those the stored keys name: a listed
    // variant no key names yet (a U3 cache had ~1,950 of them) was found "not in the cache" at every start, built
    // again and its files written again, although they were on disk.
    if (std::getenv("BB_VARIANT_SHIP")) {
        for (const auto& name : db.ListBlobNames(Storage::BlobType::ShaderMeta)) {
            char* end = nullptr;
            const u64 hash = std::strtoull(name.c_str(), &end, 16);
            if (end && *end == '\0' && hash) {
                stage_hashes.push_back(hash);
            }
        }
    }
    std::ranges::sort(stage_hashes);
    stage_hashes.erase(std::unique(stage_hashes.begin(), stage_hashes.end()), stage_hashes.end());
    std::vector<LoadedStage> stages(stage_hashes.size());
    std::atomic<u32> mismatched_binaries{0};
    // bbport (object motion twins): whatever way this thread ends, no twin waits for step 5d any more.
    struct TwinStagesDone {
        ~TwinStagesDone() { g_twin_stages_pending.store(false, std::memory_order_release); }
    } twin_stages_done;
    std::atomic<u32> motion_stages_reserved{0};
    static const bool synth_variants = [] {
        const char* env = std::getenv("BB_VARIANT_SYNTH");
        return env && (env[0] == '1' || env[0] == '2');
    }();
    static const bool synth_copy_mtype = [] {
        const char* env = std::getenv("BB_VARIANT_SYNTH");
        return env && env[0] == '2';
    }();
    static const bool replay_variants = [] {
        const char* env = std::getenv("BB_VARIANT_REPLAY");
        return env && env[0] == '1';
    }();
    // bbport: the preparation page shows loading the stored shaders as its first step.
    std::atomic<u32> stages_loaded{0};
    if (full_preparation) {
        BbOverlay::SetShaderPreparation(3, 0, u32(stages.size()));
    }
    ParallelFor(stages.size(), threads, [&](size_t i) {
        struct Loaded {
            std::atomic<u32>& n;
            bool show;
            u32 total;
            ~Loaded() {
                const u32 done = n.fetch_add(1, std::memory_order_relaxed) + 1;
                if (show) {
                    BbOverlay::SetShaderPreparation(3, done, total);
                }
            }
        } loaded{stages_loaded, full_preparation, u32(stages.size())};
        auto& stage = stages[i];
        std::vector<u8> meta_blob;
        db.Load(Storage::BlobType::ShaderMeta, fmt::format("{:#018x}", stage_hashes[i]),
                meta_blob);
        if (meta_blob.empty()) {
            return;
        }
        Serialization::Archive meta_ar{std::move(meta_blob)};
        stage.program = std::make_unique<Program>();
        stage.spec.info = &stage.program->info;
        std::optional<Shader::Gcn::FetchShaderData> unused;
        // bbport: the scaled movie shader and the clamped bloom shader depend on settings; they
        // are translated each run (and never saved, SaveShaderBinary).
        u64 checksum = 0;
        if (!LoadShaderMeta(meta_ar, stage.program->info, unused, stage.spec, stage.perm_idx,
                            &checksum, &stage.inputs)) {
            stage.stale = true;
            stage.program.reset();
            return;
        }
        if (Shader::Backend::SPIRV::IsForcedShader(stage.program->info.pgm_hash) ||
            BbMovieShaderScaled(stage.program->info.pgm_hash) ||
            BbNanGuard::BloomClampShader(stage.program->info.pgm_hash) ||
            BbFocusFix::FocusCentreShader(stage.program->info.pgm_hash)) {
            stage.program.reset();
            return;
        }
        stage.parsed = true;
        stage.checksum = checksum;
        // Motion shaders need the session's buffer addresses: without them the slot is only
        // reserved, so a later permutation cannot take its index. bbport (object motion twins): the
        // twins' stages (the motion permutations) are loaded now only when they are prepared (step
        // 5c); with the characters' vectors on, after the start-up hold (step 5d: ~11,000 modules,
        // 0.45 s on a slow CPU before the game could select); with them off never (slots reserved).
        const auto& info = stage.program->info;
        const bool motion_stage =
            (info.hw_stage == Shader::HwStage::Vertex && stage.spec.runtime_info.hw.vs.motion_vectors) ||
            (info.hw_stage == Shader::HwStage::Fragment && stage.spec.runtime_info.hw.fs.motion_vectors);
        if (motion_stage && (Shader::MotionVectors::positions_address == 0 || !prepare_twins)) {
            if (Shader::MotionVectors::positions_address != 0 && Shader::MotionVectors::characters) {
                stage.deferred = true;
                g_twin_stages_pending.store(true, std::memory_order_release);
            }
            motion_stages_reserved.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        std::vector<u32> spv{};
        LoadBinary(db, info.pgm_hash, stage.perm_idx, spv);
        if (spv.empty()) {
            // bbport (shader variant list): translated again from the game's files below.
            if (replay_variants && stage.inputs.present && checksum) {
                stage.checksum = checksum;
                stage.replay = true;
                stage.pgm_hash = info.pgm_hash;
                stage.hw_stage = info.hw_stage;
                stage.sw_stage = info.sw_stage;
                stage.flat = info.flattened_ud_buf;
                if (synth_variants) {
                    stage.stored_info = std::make_unique<Shader::Info>(info);
                }
            }
            return;
        }
        if (BinaryChecksum(spv) != checksum) {
            // Not this meta's binary (or none saved with it): both files go, and the shader is
            // translated again when first used (and saved as a new pair).
            mismatched_binaries.fetch_add(1, std::memory_order_relaxed);
            db.Remove(Storage::BlobType::ShaderMeta, fmt::format("{:#018x}", stage_hashes[i]));
            db.Remove(Storage::BlobType::ShaderBinary,
                      BinaryName(info.pgm_hash, stage.perm_idx));
            return;
        }
        stage.module = CompileSPV(spv, device);
    });
    // bbport (shader variant list): BB_VARIANT_LIST_OUT=<file> writes every stored variant as a line;
    // BB_VARIANT_LIST=<file> builds each listed variant from the game files and its line alone (code and stage
    // registers from the files, descriptors made from the specialization) and compares the binary with the line's
    // checksum, or with any stored variant of that shader.
    if (const char* out = std::getenv("BB_VARIANT_LIST_OUT")) {
        if (std::FILE* f = std::fopen(out, "w")) {
            u32 n = 0;
            for (const auto& stage : stages) {
                if (stage.parsed) {
                    std::fprintf(f, "%s\n",
                                 VariantLine(stage.program->info.pgm_hash, stage.perm_idx,
                                             stage.checksum, stage.spec)
                                     .c_str());
                    ++n;
                }
            }
            std::fclose(f);
            std::printf("Variant list: %u variants written to %s\n", n, out);
        }
    }
    if (const char* in = std::getenv("BB_VARIANT_LIST")) {
        const double t_list = elapsed_ms();
        std::vector<ListedVariant> listed;
        u32 unparsed = 0;
        if (std::FILE* f = std::fopen(in, "r")) {
            std::string line;
            int c;
            while ((c = std::fgetc(f)) != EOF) {
                if (c != '\n') {
                    line += char(c);
                    continue;
                }
                if (auto v = ParseVariantLine(line)) {
                    listed.push_back(std::move(*v));
                } else if (!line.empty()) {
                    ++unparsed;
                }
                line.clear();
            }
            std::fclose(f);
        }
        std::unordered_map<u64, std::set<u64>> stored_checksums;
        for (const auto& stage : stages) {
            if (stage.parsed && stage.checksum) {
                stored_checksums[stage.program->info.pgm_hash].insert(stage.checksum);
            }
        }
        std::set<u64> wanted;
        std::unordered_map<u64, u32> wanted_types; // a hash's first listed stage
        for (const auto& v : listed) {
            wanted.insert(v.hash);
            wanted_types.try_emplace(v.hash, ShaderTypeOf(v.spec.runtime_info.hw_stage));
        }
        u64 scanned = 0;
        std::unordered_map<u64, std::vector<u32>> registers;
        const auto code = ReadGameShaderCode(wanted, &scanned, &registers, &wanted_types);
        std::atomic<u32> same{0}, differ{0}, no_reference{0}, no_code{0}, failed{0};
        std::mutex shown_mutex;
        u32 shown = 0;
        ForListedVariants(listed, threads, [&](size_t i, Shader::Backend::Bindings& end) -> bool {
            const auto& v = listed[i];
            const auto it = code.find(v.hash);
            const auto rit = registers.find(v.hash);
            if (it == code.end() || rit == registers.end()) {
                no_code.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            std::vector<u32> spv;
            std::unique_ptr<Shader::Info> built_info;
            Shader::StageSpecialization built_spec;
            const auto module = BuildListedVariant(v, it->second, rit->second, spv, built_info, built_spec, &end);
            if (!built_info) {
                failed.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            if (module) {
                device.destroyShaderModule(module);
            }
            const auto& draw = v.spec.runtime_info;
            const u64 sum = BinaryChecksum(spv);
            // BB_VARIANT_LIST_SUMS=<file>: each built line's binary checksum (offline scoring of predictions), then the
            // line of the specialization the game computes for it, without perm= and ck=: lines of one shader with the
            // same specialization must have the same binary (the exact variant key's twin check).
            static std::FILE* sums = [] {
                const char* path = std::getenv("BB_VARIANT_LIST_SUMS");
                return path ? std::fopen(path, "w") : nullptr;
            }();
            if (sums) {
                const std::string built_line = ListLineBody(VariantLine(v.hash, v.perm, 0, built_spec));
                std::scoped_lock lk{shown_mutex};
                std::fprintf(sums, "%016llx %u %zu %016llx\t%s\n", (unsigned long long)v.hash,
                             u32(v.spec.runtime_info.hw_stage), v.perm, (unsigned long long)sum,
                             built_line.c_str());
                std::fflush(sums);
            }
            const auto ref = stored_checksums.find(v.hash);
            const bool has_reference = !v.checksums.empty() || ref != stored_checksums.end();
            const bool ok = std::ranges::find(v.checksums, sum) != v.checksums.end() ||
                            (ref != stored_checksums.end() && ref->second.contains(sum));
            if (!has_reference) {
                no_reference.fetch_add(1, std::memory_order_relaxed);
            } else if (ok) {
                same.fetch_add(1, std::memory_order_relaxed);
            } else {
                differ.fetch_add(1, std::memory_order_relaxed);
                std::scoped_lock lk{shown_mutex};
                if (shown++ < 8) {
                    std::printf("Variant list: %016llx (hw %u, perm %zu) differs\n",
                                (unsigned long long)v.hash, u32(draw.hw_stage), v.perm);
                }
            }
            return true;
        });
        std::printf("Variant list: %zu listed (%u unreadable lines); built from the game files: %u identical, %u "
                    "differ, %u without a reference, %u without code, %u faulted (%.0f ms)\n",
                    listed.size(), unparsed, same.load(), differ.load(), no_reference.load(), no_code.load(),
                    failed.load(), elapsed_ms() - t_list);
    }
    // Everything is read: an archived cache turns writable now (the game saves what it compiles).
    db.FinishPreload();
    if (full_preparation) {
        BbOverlay::SetShaderPreparation(0, 0, 0);
    }

    const double t_shaders = elapsed_ms();

    // 3. Into the program cache, in order. A permutation lives at its original index.
    std::unordered_map<u64, LoadedStage*> by_hash;
    std::vector<Program*> owners;
    std::unordered_set<u64> stale_stages; // metas of another version: their numbers are free again
    for (size_t i = 0; i < stages.size(); ++i) {
        auto& stage = stages[i];
        if (stage.stale) {
            stale_stages.insert(stage_hashes[i]);
        }
        if (!stage.parsed) {
            continue;
        }
        by_hash.emplace(stage_hashes[i], &stage);
        const u64 pgm_hash = stage.program->info.pgm_hash;
        const auto [it_pgm, new_program] = program_cache.try_emplace(pgm_hash);
        if (new_program) {
            it_pgm.value() = std::move(stage.program);
            owners.push_back(it_pgm.value().get());
        }
        Program* program = it_pgm.value().get();
        stage.owner = program;
        stage.spec.info = &program->info;
        stage.fetch_shader = stage.spec.fetch_shader_data;
        program->modules.resize(std::max(program->modules.size(), stage.perm_idx + 1));
        if (!stage.module) {
            continue; // slot reserved
        }
        if (!new_program) {
            const auto found =
                std::ranges::find(program->modules, stage.spec, &Program::Module::spec);
            if (found != program->modules.end() && found->module) {
                // The same permutation under another index: a store holding more than one
                // cache generation. Leave this pipeline to compile at runtime.
                device.destroyShaderModule(stage.module);
                stage.module = vk::ShaderModule{};
                LOG_WARNING(Render_Vulkan,
                            "Cached permutation {} of {:x} conflicts with index {}, skipping "
                            "preload",
                            stage.perm_idx, pgm_hash,
                            std::distance(program->modules.begin(), found));
                continue;
            }
        }
        program->modules[stage.perm_idx] = {stage.module, stage.spec};
        stage.ready = true;
    }
    const double t_programs = elapsed_ms();

    // bbport (object motion twins, step 5d): the deferred twins' stages (step 2) into their reserved slots, unless the
    // game made the same permutation meanwhile. Idempotent; afterwards a twin's draw may load its twin.
    const auto load_deferred_twin_stages = [&](u32 load_threads) {
        std::vector<size_t> todo;
        for (size_t i = 0; i < stages.size(); ++i) {
            if (stages[i].deferred && stages[i].owner) {
                todo.push_back(i);
            }
        }
        if (todo.empty()) {
            g_twin_stages_pending.store(false, std::memory_order_release);
            return;
        }
        const double t_load = elapsed_ms();
        std::atomic<u32> bad{0};
        ParallelFor(todo.size(), load_threads, [&](size_t j) {
            auto& stage = stages[todo[j]];
            std::vector<u32> spv{};
            LoadBinary(db, stage.owner->info.pgm_hash, stage.perm_idx, spv);
            if (spv.empty() || BinaryChecksum(spv) != stage.checksum) {
                bad.fetch_add(1, std::memory_order_relaxed); // translated again if ever needed
                return;
            }
            stage.module = CompileSPV(spv, device);
        });
        u32 installed = 0, taken = 0;
        {
            std::unique_lock lk{programs_mutex};
            for (const size_t i : todo) {
                auto& stage = stages[i];
                stage.deferred = false;
                if (!stage.module) {
                    continue;
                }
                auto& modules = stage.owner->modules;
                const auto found = std::ranges::find(modules, stage.spec, &Program::Module::spec);
                if (stage.perm_idx < modules.size() && !modules[stage.perm_idx].module &&
                    (found == modules.end() || !found->module)) {
                    modules[stage.perm_idx] = {stage.module, stage.spec};
                    stage.ready = true;
                    ++installed;
                } else {
                    device.destroyShaderModule(stage.module);
                    stage.module = vk::ShaderModule{};
                    ++taken;
                }
            }
        }
        g_twin_stages_pending.store(false, std::memory_order_release);
        std::printf("Motion twins: %u twin shader variants loaded behind the game in %.0f ms (%u threads; %u taken by "
                    "the game first, %u without a matching binary)\n",
                    installed, elapsed_ms() - t_load, load_threads, taken, bad.load());
    };

    // 4. The programs are final: selection may start. (A permutation the game needs that is
    // not stored is appended behind the stored ones, as the reserved slots promise.)
    std::array<Shader::RuntimeInfo, MaxShaderStages> no_runtime_infos{};
    ParallelFor(owners.size(), threads, [&](size_t i) {
        owners[i]->info_template = std::make_unique<Shader::Info>(owners[i]->info);
    });
    warm_done.store(true, std::memory_order_release);
    warm_done.notify_all();
    const double t_ready = elapsed_ms();

    // 5. The pipelines themselves, on all threads, while the game already runs: each goes into
    // the map as it is done, unless the game built the same one first. They are built from
    // the programs' template Infos (the game refreshes the programs' own per draw) and then
    // pointed at the programs' Infos.
    std::atomic<u32> num_pipelines{0};
    // bbport: why a stored pipeline was not preloaded (the "stale" count): a stage not in the cache, the game built
    // it first, or the driver refused it.
    std::atomic<u32> stale_no_stage{0}, stale_game_first{0}, stale_refused{0}, stale_bindings{0};
    // bbport: stored keys that can never be right are removed from the cache: a key naming a stage whose meta is of
    // another version (the game reuses that number for its next new permutation of the shader, and the key would then
    // pair another variant), or one whose stages do not chain (such a key from a long-lived cache was the AMD crash of
    // 0.3.6.44). Keys from the shipped lists (after the cache's own) are not stored files. The cache tools read
    // players' caches as they are (BB_SPEC_DUMP, BB_KEY_DUMP, BB_VARIANT_LIST_OUT): nothing is removed then.
    static const bool prune_keys = !std::getenv("BB_SPEC_DUMP") && !std::getenv("BB_KEY_DUMP") &&
                                   !std::getenv("BB_VARIANT_LIST_OUT");
    std::atomic<u32> removed_stale{0}, removed_unchained{0};
    const auto remove_key = [&](size_t i, std::atomic<u32>& counter) {
        if (!prune_keys || i >= names.size()) {
            return;
        }
        db.Remove(Storage::BlobType::PipelineKey, names[i]);
        stored[i].parsed = false; // not tried again by the list round
        ++counter;
    };
    // bbport: the shipped list's graphics keys (after the cache's own, i >= names.size()) name stages by the list's
    // numbers; the variant ship below works out the cache's number of each listed variant and rewrites them. Until
    // then they wait (a list number the cache uses for another variant would pair the wrong one).
    const bool ship_active = std::getenv("BB_VARIANT_SHIP") != nullptr;
    std::atomic<bool> defer_list_keys{ship_active};
    // bbport (object motion twins): only step 5c builds the twins (the stored and listed phases skip them).
    std::atomic<bool> building_twins{false};
    const auto build_stored = [&](size_t i) {
        auto& entry = stored[i];
        if (!entry.parsed || entry.twin != building_twins.load(std::memory_order_relaxed)) {
            return;
        }
        if (i >= names.size() && !entry.compute && defer_list_keys.load(std::memory_order_relaxed)) {
            return;
        }
        // bbport: the variant ship's pass goes over every key again (the cache's keys naming a listed variant are
        // built then); one the stored phase preloaded was counted "built by the game first" there.
        if (entry.built) {
            return;
        }
        if (entry.compute) {
            const auto it = by_hash.find(entry.ckey.value);
            if (it == by_hash.end() || !it->second->ready) {
                ++stale_no_stage;
                if (stale_stages.contains(entry.ckey.value)) {
                    remove_key(i, removed_stale);
                }
                return;
            }
            {
                std::shared_lock lock{pipelines_mutex};
                if (compute_pipelines.contains(entry.ckey)) {
                    ++stale_game_first;
                    return;
                }
            }
            auto pipeline = std::make_unique<ComputePipeline>(
                instance, scheduler, desc_heap, profile, *pipeline_cache, entry.ckey,
                *it->second->owner->info_template, it->second->module, entry.csdata, true);
            // bbport: a cached pipeline the driver cannot create (a new driver, or one saved by a
            // build that stopped on it) is left to compile when the game uses it.
            if (!pipeline->IsValid()) {
                ++stale_refused;
                return;
            }
            pipeline->RebindStage(&it->second->owner->info);
            std::unique_lock lock{pipelines_mutex};
            const bool added = compute_pipelines.try_emplace(entry.ckey, std::move(pipeline)).second;
            num_pipelines += added;
            entry.built = added;
            lock.unlock();
            if (added && entry.renumbered) {
                RegisterPipelineData(entry.ckey, entry.csdata);
            }
            return;
        }
        std::array<const Shader::Info*, MaxShaderStages> infos{};
        std::array<const Shader::Info*, MaxShaderStages> program_infos{};
        std::array<vk::ShaderModule, MaxShaderStages> modules{};
        std::optional<Shader::Gcn::FetchShaderData> fetch_shader;
        std::array<u32, MaxShaderStages> starts{}, counts{};
        bool clip_jitter = false;
        for (u32 stage = 0; stage < MaxShaderStages; ++stage) {
            const auto hash = entry.gkey.stage_hashes[stage];
            if (!hash) {
                continue;
            }
            const auto it = by_hash.find(hash);
            if (it == by_hash.end() || !it->second->ready) {
                ++stale_no_stage;
                for (const auto h : entry.gkey.stage_hashes) {
                    if (h && stale_stages.contains(h)) {
                        remove_key(i, removed_stale);
                        break;
                    }
                }
                return;
            }
            infos[stage] = it->second->owner->info_template.get();
            program_infos[stage] = &it->second->owner->info;
            modules[stage] = it->second->module;
            starts[stage] = it->second->spec.start.unified;
            const auto& own_spec = it->second->spec;
            clip_jitter |= own_spec.runtime_info.hw_stage == Shader::HwStage::Vertex &&
                           own_spec.runtime_info.hw.vs.clip_jitter != 0;
            // (runtime_info.h, ClipJitter) A stored vertex shader from before the jitter moved into the shaders: left
            // to the game, which builds it with the jitter code. Mixed with new ones, the depth pre-pass and the main
            // pass of the same geometry would take the jitter two ways and could miss each other's depth. Its
            // key goes (no use to this driver again; the preparation, run again by the stamp, builds the new ones).
            if (Shader::ClipJitter::enabled && own_spec.runtime_info.hw_stage == Shader::HwStage::Vertex &&
                !own_spec.runtime_info.hw.vs.clip_disable && own_spec.runtime_info.hw.vs.clip_jitter == 0) {
                ++stale_no_stage;
                remove_key(i, removed_stale);
                return;
            }
            counts[stage] = u32(own_spec.buffers.size() + own_spec.images.size() + own_spec.samplers.size());
            if (it->second->fetch_shader) {
                fetch_shader = it->second->fetch_shader;
            }
        }
        // bbport: one descriptor set holds the stages' resources in stage order (fragment first), each stage's
        // numbered on from where the one before ends (BuildDescSetLayout). A stored stage translated for another
        // start (a variant list's recorded start, from a device whose fragment shader used another number of
        // bindings) does not fit this layout: NVIDIA lets it through, AMD fails the pipeline and then crashes in
        // its driver (VUID-VkGraphicsPipelineCreateInfo-layout-07988). Leave such a pipeline to the game.
        if (!entry.gkey.split_sets) {
            // Two counts per stage, as the game numbers the next stage on (Info::AddBindings: one per buffer, image
            // and sampler; not NumBindings, which reads a T# a stored template does not hold):
            // - the program's template, from which the layout below is built: a pipeline is only built when the
            //   stages chain by it;
            // - the permutation's own specialization: a key that chains by it is a pipeline the game makes (a
            //   permutation of the program that binds fewer resources than its template), kept in the cache and
            //   left to the game; one that chains by neither is removed.
            u32 next = 0, next_own = 0;
            bool fits = true, own = true;
            for (u32 stage = 0; stage < MaxShaderStages; ++stage) {
                if (!infos[stage]) {
                    continue;
                }
                fits = fits && starts[stage] == next;
                own = own && starts[stage] == next_own;
                const auto& info = *infos[stage];
                next += static_cast<u32>(info.buffers.size() + info.images.size() + info.samplers.size());
                next_own += counts[stage];
            }
            // BB_PRELOAD_BINDINGS_LOG=1 (diagnosis): each graphics key's stages as the check sees them.
            static const bool bindings_log = [] {
                const char* env = std::getenv("BB_PRELOAD_BINDINGS_LOG");
                return env && env[0] == '1';
            }();
            if (bindings_log) {
                char line[512];
                int n = std::snprintf(line, sizeof(line), "Preload bindings: key %zu%s%s:", i, fits ? "" : " !fits",
                                      own ? "" : " !own");
                for (u32 stage = 0; stage < MaxShaderStages && n > 0 && n < int(sizeof(line)); ++stage) {
                    if (!infos[stage]) {
                        continue;
                    }
                    const auto& t = *infos[stage];
                    const auto it = by_hash.find(entry.gkey.stage_hashes[stage]);
                    const auto& sp = it->second->spec;
                    n += std::snprintf(line + n, sizeof(line) - n,
                                       " [%u %x/%zu start %u template %zu stored %u spec %zu]", stage,
                                       static_cast<unsigned>(t.pgm_hash), it->second->perm_idx, starts[stage],
                                       t.buffers.size() + t.images.size() + t.samplers.size(), counts[stage],
                                       sp.buffers.size() + sp.images.size() + sp.samplers.size());
                }
                std::printf("%s\n", line);
            }
            if (!fits) {
                ++stale_bindings;
                if (!own) {
                    remove_key(i, removed_unchained);
                }
                return;
            }
        }
        // The game may need (and build) the same pipeline meanwhile: build it only once.
        const u64 claim_id = std::hash<GraphicsPipelineKey>{}(entry.gkey) ^ PipelineClaimTag;
        AcquireClaim(claim_id);
        {
            std::shared_lock lock{pipelines_mutex};
            if (graphics_pipelines.contains(entry.gkey)) {
                ++stale_game_first;
                ReleaseClaim(claim_id);
                return;
            }
        }
        auto pipeline = std::make_unique<GraphicsPipeline>(
            instance, scheduler, desc_heap, profile, entry.gkey, *pipeline_cache, infos,
            no_runtime_infos, fetch_shader, modules, entry.gsdata, true);
        if (!pipeline->IsValid()) {
            ++stale_refused;
            ReleaseClaim(claim_id);
            return;
        }
        pipeline->RebindStages(program_infos);
        pipeline->SetClipJitter(clip_jitter);
        bool added = false;
        {
            std::unique_lock lock{pipelines_mutex};
            added = graphics_pipelines.try_emplace(entry.gkey, std::move(pipeline)).second;
            num_pipelines += added;
            entry.built = added;
        }
        // A list key in this cache's numbers is saved as the cache's own: the next launch loads the variants it names
        // (the cache loads the variants its keys name) and needs no rebuild. So is a twin the preparation derived.
        if (added && (entry.renumbered || entry.derived)) {
            RegisterPipelineData(entry.gkey, std::hash<GraphicsPipelineKey>{}(entry.gkey), entry.gsdata);
        }
        ReleaseClaim(claim_id);
    };
    // The hold below lasts until the listed variants are built too (step 5b), so no shader work is left behind the game.
    bool held = false, held_page = false;
    std::chrono::steady_clock::time_point held_since{};
    // bbport: one page judge for the whole hold: the stored phase (the cache's own keys and the compute keys) and the
    // variant ship's (the list's graphics keys, which wait for it). Each key counts once, in the phase that builds it;
    // the projection is the time per key so far times the keys left in both. A start whose keys are mostly the list's
    // (Uncharted 3 on AMD: ~9,500 of ~12,000 built in the ship phase) froze ~11 s without the page: the stored phase
    // counted the waiting list keys as done and projected under 3 s.
    struct HoldJudge {
        bool on = false; ///< the game is held and the page is allowed
        std::chrono::steady_clock::time_point start{};
        std::atomic<u32> done{0};
        std::atomic<bool> raised{false};
    } judge;
    // (The stored twins are not built in either phase: not counted.)
    const size_t judged_total = stored.size() - stored_twins;
    const auto judge_counted = [&](size_t i, bool ship_phase) {
        if (stored[i].twin) {
            return false;
        }
        const bool list_key = i >= names.size() && !stored[i].compute;
        return ship_phase ? list_key : !(ship_active && list_key);
    };
    const auto judge_note = [&](size_t i, bool ship_phase) {
        if (!judge.on || !judge_counted(i, ship_phase)) {
            return;
        }
        const u32 done = judge.done.fetch_add(1, std::memory_order_relaxed) + 1;
        if (judge.raised.load(std::memory_order_relaxed) || done % 64 != 0 || done >= judged_total) {
            return;
        }
        const double ms =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - judge.start).count();
        const double left_ms = ms / done * double(judged_total - done);
        if (ms > 1000.0 && left_ms > 3000.0 && !judge.raised.exchange(true)) {
            std::printf("Preparation: the graphics driver compiles the shaders again (%u of %zu pipelines in %.0f ms, "
                        "about %.0f s left%s): the page shows\n",
                        done, judged_total, ms, left_ms / 1000.0, ship_phase ? ", in the listed variants' phase" : "");
            BbOverlay::SetPreparationRebuild(true);
            BbOverlay::SetPreparationScreen(true);
        }
    };
    // bbport: a large cache (a prepared list) shows the same "Preparing pipelines" progress as the list build.
    if (stored.size() >= 500) {
        // A later launch (no page) builds these behind the game. With the graphics driver's own cache warm that takes
        // about a second; with it cold (a driver update, the driver's cache cleared or full) it took 25-35 s for
        // Uncharted 3, the game reached play first and built ~140 of them itself on its drawing thread (a slump of
        // several seconds right after the start). So the game's threads wait while they are built (as for the page;
        // BB_PREP_HOLD=0: they run), and when the rest would take more than 3 s the page shows, saying why.
        static const bool hold_allowed = [] {
            const char* env = std::getenv("BB_PREP_HOLD");
            return !(env && env[0] == '0');
        }();
        // BB_PREP_FREEZE=0 makes runtime_freeze_guest a no-op: there is no hold then (the game runs, so no page over
        // it either), and the log says so instead of "the game waited".
        static const bool freeze_enabled = [] {
            const char* env = std::getenv("BB_PREP_FREEZE");
            return !(env && env[0] == '0');
        }();
        // BB_PREP_SCREEN=0 forces every preparation page off, this one too (the hold itself stays).
        static const bool page_allowed = [] {
            const char* env = std::getenv("BB_PREP_SCREEN");
            return !(env && env[0] == '0');
        }();
        const bool hold = !prep_screen && !prepare_only && hold_allowed && freeze_enabled;
        if (!prep_screen && !prepare_only && hold_allowed && !freeze_enabled) {
            std::printf("Preparation: BB_PREP_FREEZE=0, the game runs while %zu stored pipelines are built\n",
                        stored.size());
        }
        if (hold) {
            runtime_freeze_guest(1);
        }
        const auto hold_start = std::chrono::steady_clock::now();
        judge.on = hold && page_allowed;
        judge.start = hold_start;
        BbOverlay::SetShaderPreparation(2, 0, u32(stored.size()));
        std::atomic<u32> stored_done{0};
        ParallelFor(stored.size(), threads, [&](size_t i) {
            build_stored(i);
            const u32 done = stored_done.fetch_add(1, std::memory_order_relaxed) + 1;
            BbOverlay::SetShaderPreparation(2, done, u32(stored.size()));
            judge_note(i, false);
        });
        BbOverlay::SetShaderPreparation(0, 0, 0);
        held = hold;
        held_page = judge.raised.load();
        held_since = hold_start;
    } else {
        ParallelFor(stored.size(), threads, build_stored);
    }

    // bbport (variant list prototype, BB_VARIANT_SHIP=<lines>): the listed variants the cache does not hold are built
    // from the game files behind the game (BuildListedVariant), put into the program cache (unless the game made the
    // same permutation first) and saved; then the stored pipelines naming them are built.
    std::deque<LoadedStage> shipped;
    if (const char* ship = std::getenv("BB_VARIANT_SHIP")) {
        const double t_ship = elapsed_ms();
        BbOverlay::SetShaderPreparation(1, 0, 0);
        // Behind the game: half the warm-up threads (BB_SHIP_THREADS), so play keeps its share of the CPU; all of
        // them while the full-screen page or the start-up hold holds the game (it needs no share then).
        u32 ship_threads = (full_preparation || held) ? threads : std::max<u32>(1, threads / 2);
        if (const char* env = std::getenv("BB_SHIP_THREADS")) {
            ship_threads = std::clamp<u32>(u32(std::atoi(env)), 1, 64);
        }
        // bbport: a variant's number is its order in the cache that made it, so the list's numbers and this cache's
        // differ for a cache made before the list (play first, or an earlier list). ship_remap: a list stage hash ->
        // the cache's stage hash of the same variant; the list's keys are rewritten with it before they are built.
        std::unordered_map<u64, u64> ship_remap;
        u32 same_number = 0, other_number = 0, number_taken = 0;
        std::unordered_map<u64, std::vector<std::pair<size_t, std::string>>> cached_bodies; // per shader
        std::vector<ListedVariant> listed;
        if (std::FILE* f = std::fopen(ship, "r")) {
            std::string line;
            int c;
            while ((c = std::fgetc(f)) != EOF) {
                if (c != '\n') {
                    line += char(c);
                    continue;
                }
                if (auto v = ParseVariantLine(line)) {
                    const u64 list_hash = HashCombine(v->hash, v->perm);
                    const auto it = by_hash.find(list_hash);
                    // Predicted lines (image setups by slot, a start taken from a listed pixel shader) cannot be
                    // compared before they are built: as before, the cache's variant of that number counts.
                    const bool comparable = !v->by_slot && !v->start_from_ps;
                    if (!comparable) {
                        if (it != by_hash.end()) {
                            ++same_number;
                        } else {
                            listed.push_back(std::move(*v));
                        }
                        line.clear();
                        continue;
                    }
                    // A variant is the same when its line is (apart from perm= and ck=): the specialization alone
                    // cannot tell, part of its runtime info comes from the game's registers when it is built.
                    const std::string body = ListLineBody(line);
                    auto [bit, fresh] = cached_bodies.try_emplace(v->hash);
                    if (fresh) {
                        std::shared_lock lk{programs_mutex};
                        if (const auto pit = program_cache.find(v->hash); pit != program_cache.end()) {
                            const auto& modules = pit.value()->modules;
                            for (size_t j = 0; j < modules.size(); ++j) {
                                if (modules[j].module && modules[j].spec.Valid() &&
                                    by_hash.contains(HashCombine(v->hash, j))) {
                                    bit->second.emplace_back(
                                        j, ListLineBody(VariantLine(v->hash, j, 0, modules[j].spec)));
                                }
                            }
                        }
                    }
                    std::optional<size_t> match;
                    for (const auto& [j, cached_body] : bit->second) {
                        if (cached_body == body) {
                            match = j;
                            if (j == v->perm) {
                                break;
                            }
                        }
                    }
                    if (match && *match == v->perm) {
                        ++same_number;
                        line.clear();
                        continue;
                    }
                    if (match) {
                        ship_remap[list_hash] = HashCombine(v->hash, *match);
                        ++other_number;
                        line.clear();
                        continue;
                    }
                    if (it != by_hash.end()) {
                        ++number_taken; // built and given a number of its own
                    }
                    listed.push_back(std::move(*v));
                }
                line.clear();
            }
            std::fclose(f);
        }
        std::set<u64> wanted;
        std::unordered_map<u64, u32> wanted_types; // a hash's first listed stage
        for (const auto& v : listed) {
            wanted.insert(v.hash);
            wanted_types.try_emplace(v.hash, ShaderTypeOf(v.spec.runtime_info.hw_stage));
        }
        u64 scanned = 0;
        std::unordered_map<u64, std::vector<u32>> registers;
        const auto code = ReadGameShaderCode(wanted, &scanned, &registers, &wanted_types);
        const double t_read = elapsed_ms();
        std::atomic<u32> built{0}, taken{0}, failed{0}, no_code{0}, progress{0};
        std::mutex shipped_mutex;
        BbOverlay::SetShaderPreparation(1, 0, u32(listed.size()));
        std::vector<std::pair<u64, LoadedStage*>> new_stages;
        ForListedVariants(listed, ship_threads, [&](size_t i, Shader::Backend::Bindings& end) -> bool {
            const auto& v = listed[i];
            BbOverlay::SetShaderPreparation(1, progress.fetch_add(1, std::memory_order_relaxed) + 1,
                                            u32(listed.size()));
            const auto it = code.find(v.hash);
            const auto rit = registers.find(v.hash);
            if (it == code.end() || rit == registers.end()) {
                no_code.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            std::vector<u32> spv;
            std::unique_ptr<Shader::Info> info;
            Shader::StageSpecialization spec;
            const auto module = BuildListedVariant(v, it->second, rit->second, spv, info, spec, &end);
            if (!info || !module) {
                failed.fetch_add(1, std::memory_order_relaxed);
                std::printf("Variant ship: listed variant %016llx perm %zu could not be built\n",
                            static_cast<unsigned long long>(v.hash), v.perm);
                return false;
            }
            built.fetch_add(1, std::memory_order_relaxed);
            Program* program{};
            // The game's own module of this permutation when it was first (its pipelines are still built below).
            vk::ShaderModule existing{};
            Shader::StageSpecialization existing_spec;
            Program* existing_owner{};
            // The number it ends up under: the list's when that is free in this cache, the one of the same variant
            // already there, or a new one behind the cache's (the list's number holds another variant here).
            size_t number = v.perm;
            const u64 list_hash = HashCombine(v.hash, v.perm);
            const bool list_number_used = by_hash.contains(list_hash);
            {
                // The game is running (selection started at warm_done): GetProgram takes a new permutation's index
                // from the module count under this program's claim and appends after compiling. Without the claim a
                // listed permutation placed here could take that index first (two specializations, one stage hash).
                AcquireClaim(v.hash);
                std::unique_lock lk{programs_mutex};
                auto [it_pgm, created] = program_cache.try_emplace(v.hash);
                if (created) {
                    it_pgm.value() = std::make_unique<Program>();
                    it_pgm.value()->info = *info;
                }
                program = it_pgm.value().get();
                if (!program->info_template) {
                    program->info_template = std::make_unique<Shader::Info>(program->info);
                }
                auto& modules = program->modules;
                modules.resize(std::max(modules.size(), v.perm + 1));
                const auto found = std::ranges::find(modules, spec, &Program::Module::spec);
                if (found != modules.end() && found->module) {
                    // The same variant is there (the game made it first, or the cache holds it under another number).
                    number = size_t(std::distance(modules.begin(), found));
                    existing = found->module;
                    existing_spec = found->spec;
                    existing_owner = program;
                    program = nullptr;
                } else {
                    // A number of the cache's own (a stored variant, a reserved slot, or one the game made meanwhile)
                    // is not taken over: the variant goes behind them.
                    if (list_number_used || modules[v.perm].module) {
                        number = modules.size();
                        modules.resize(number + 1);
                    }
                    spec.info = &program->info;
                    modules[number] = {module, spec};
                }
                lk.unlock();
                ReleaseClaim(v.hash);
            }
            const u64 perm_hash = HashCombine(v.hash, number);
            if (!program) {
                taken.fetch_add(1, std::memory_order_relaxed);
                device.destroyShaderModule(module);
                // The stored pipelines naming this permutation are built with the module already there.
                if (existing && existing_owner) {
                    std::scoped_lock lk{shipped_mutex};
                    if (number != v.perm) {
                        ship_remap[list_hash] = perm_hash;
                    }
                    auto& stage = shipped.emplace_back();
                    stage.parsed = true;
                    stage.ready = true;
                    stage.owner = existing_owner;
                    stage.module = existing;
                    stage.spec = existing_spec;
                    stage.perm_idx = number;
                    stage.fetch_shader = existing_spec.fetch_shader_data;
                    new_stages.emplace_back(perm_hash, &stage);
                }
                return true; // built (its end bindings count)
            }
            // Saved like a shader translated in play: the next launch loads it from the cache. A binary that depends on
            // settings (the scaled movie shader, the clamped bloom shader, ...) is not: it is prepared each launch.
            if (!Shader::Backend::SPIRV::IsForcedShader(v.hash) && !BbMovieShaderScaled(v.hash) &&
                !BbNanGuard::BloomClampShader(v.hash) && !BbFocusFix::FocusCentreShader(v.hash)) {
                RegisterShaderBinary(std::move(spv), v.hash, number);
            }
            RegisterShaderMeta(*info, spec.fetch_shader_data, spec, perm_hash, number);
            std::scoped_lock lk{shipped_mutex};
            if (number != v.perm) {
                ship_remap[list_hash] = perm_hash;
            }
            auto& stage = shipped.emplace_back();
            stage.parsed = true;
            stage.ready = true;
            stage.owner = program;
            stage.module = module;
            stage.spec = spec;
            stage.perm_idx = number;
            stage.fetch_shader = spec.fetch_shader_data;
            new_stages.emplace_back(perm_hash, &stage);
            return true;
        });
        for (const auto& [perm_hash, stage] : new_stages) {
            by_hash.emplace(perm_hash, stage);
        }
        // The list's keys in this cache's numbers, then built with the cache's own.
        u32 keys_renumbered = 0;
        if (!ship_remap.empty()) {
            for (size_t i = names.size(); i < stored.size(); ++i) {
                auto& entry = stored[i];
                if (!entry.parsed) {
                    continue;
                }
                bool changed = false;
                if (entry.compute) {
                    if (const auto it = ship_remap.find(entry.ckey.value); it != ship_remap.end()) {
                        entry.ckey.value = it->second;
                        changed = true;
                    }
                } else {
                    for (auto& h : entry.gkey.stage_hashes) {
                        if (const auto it = ship_remap.find(h); h && it != ship_remap.end()) {
                            h = it->second;
                            changed = true;
                        }
                    }
                }
                entry.renumbered = changed;
                keys_renumbered += changed;
            }
        }
        defer_list_keys.store(false, std::memory_order_relaxed);
        const double t_built = elapsed_ms();
        const u32 before = num_pipelines.load();
        BbOverlay::SetShaderPreparation(2, 0, u32(stored.size()));
        std::atomic<u32> pipelines_done{0};
        ParallelFor(stored.size(), ship_threads, [&](size_t i) {
            build_stored(i);
            BbOverlay::SetShaderPreparation(2, pipelines_done.fetch_add(1, std::memory_order_relaxed) + 1,
                                            u32(stored.size()));
            judge_note(i, true);
        });
        BbOverlay::SetShaderPreparation(0, 0, 0);
        held_page = held && judge.raised.load(); // raised in either phase: released by the page, as in the stored one
        std::printf("Variant ship: %zu listed variants not in the cache; code read in %.0f ms; built %u (%u taken by "
                    "the game first, %u failed, %u without code) in %.0f ms; then %u pipelines in %.0f ms\n",
                    listed.size(), t_read - t_ship, built.load(), taken.load(), failed.load(), no_code.load(),
                    t_built - t_read, num_pipelines.load() - before, elapsed_ms() - t_built);
        std::printf("Variant ship numbers: %u listed variants under the same number in the cache, %u under another "
                    "(found before building), %u whose number the cache uses for another variant; %zu list numbers "
                    "mapped, %u list keys renumbered\n",
                    same_number, other_number, number_taken, ship_remap.size(), keys_renumbered);

        // 5c. bbport (object motion twins): with the characters' motion vectors on (BB_CHARACTER_MOTION=1), a
        // G-buffer draw (one or more targets, the scene depth, depth and stencil writes) uses its pipeline's motion
        // twin: the vertex and pixel shaders' motion permutations and the motion vector attachment. The lists hold no
        // twins, so on a full preparation each candidate key gets its twin here, behind the same hold, with the vectors
        // on or off (a release that turns them on needs no page of its own): the permutations are translated from the
        // game files and the twins built, so the driver keeps them (its cache; AMD: their binaries), and both are
        // saved in the pack like the listed variants and keys. Depth and stencil writes are dynamic state, not in a
        // key: every key that can be such a draw counts.
        // Later starts never build them here (the stored and listed phases skip every twin key): with the vectors on,
        // a twin is loaded from the driver's cache when its draw first comes, by a draw-preparation worker after it
        // handed the draw over (PipelineCache::BuildMotionTwin; the draw takes its ordinary pipeline meanwhile, the GPU
        // thread never builds or waits for a twin); with them off, a twin's stages are not even loaded (step 2).
        // Built here again only with the vectors on when the driver compiled this start's stored pipelines again
        // (more than one in ten of them was not in its cache: a driver update, its cache cleared), so their twins do
        // not compile in play either. (Not the page judge: a slow CPU raises the page with the driver's cache warm.)
        // (BB_MOTION_TWIN_PREP=0, a test of the fallback: no twins prepared, all of them made in play.)
        static const bool twin_prep = [] {
            const char* env = std::getenv("BB_MOTION_TWIN_PREP");
            return !(env && env[0] == '0');
        }();
        const u64 compiled_now = PipelineBinaries::Compiles() - compiles_at_start;
        const bool rebuild_twins = Shader::MotionVectors::characters && twins_possible && marker_twins &&
                                   compiled_now * 10 > u64(num_pipelines.load());
        if (rebuild_twins) {
            load_deferred_twin_stages(ship_threads);
        }
        if (twin_prep && (prepare_twins || rebuild_twins)) {
            const double t_twin = elapsed_ms();
            constexpr u32 fs_slot = u32(Shader::SwStage::Fragment);
            constexpr u32 vs_slot = u32(Shader::SwStage::Vertex);
            struct TwinStage {
                LoadedStage* base;
                Shader::StageSpecialization spec; ///< the base's, with the motion permutation's runtime info
                u64 hash = 0;                     ///< the twin's stage hash (0: not there)
            };
            std::deque<TwinStage> twin_stages;
            std::unordered_map<u64, TwinStage*> twin_of; // base stage hash -> its twin (null: none)
            std::vector<size_t> candidates;
            std::unordered_set<size_t> rule_outside; // (BB_TWIN_CANDIDATE_LOG: out=1)
            // Keys that could be G-buffer draws by their depth and stages, outside the twin rule: by their target
            // (blended, colour-only, depth-only passes) / by their pixel shader (the lit pass).
            u32 rule_skipped_target = 0, rule_skipped_shader = 0;
            const auto pixel_shader_of = [&](const GraphicsPipelineKey& k) -> const LoadedStage* {
                const auto it = by_hash.find(k.stage_hashes[fs_slot]);
                return it != by_hash.end() && it->second->owner && it->second->spec.Valid() ? it->second : nullptr;
            };
            const auto in_rule = [&](const GraphicsPipelineKey& k) {
                const auto* ps = pixel_shader_of(k);
                return MotionTwinRule(k, ps ? &ps->owner->info : nullptr, ps ? &ps->spec : nullptr);
            };
            const auto twin_stage = [&](u64 base_hash, Shader::HwStage want) -> TwinStage* {
                if (const auto it = twin_of.find(base_hash); it != twin_of.end()) {
                    return it->second;
                }
                const auto it = by_hash.find(base_hash);
                TwinStage* twin = nullptr;
                if (it != by_hash.end() && it->second->ready && it->second->owner && it->second->spec.Valid() &&
                    it->second->spec.runtime_info.hw_stage == want) {
                    const auto& rt = it->second->spec.runtime_info;
                    const bool ok = want == Shader::HwStage::Vertex
                                        ? !rt.hw.vs.motion_vectors && !rt.hw.vs.clip_disable
                                        : !rt.hw.fs.motion_vectors;
                    if (ok) {
                        twin = &twin_stages.emplace_back(TwinStage{it->second, it->second->spec});
                        auto& twin_rt = twin->spec.runtime_info;
                        if (want == Shader::HwStage::Vertex) {
                            twin_rt.hw.vs.motion_vectors = true;
                        } else {
                            twin_rt.hw.fs.motion_vectors = true;
                        }
                    }
                }
                twin_of.emplace(base_hash, twin);
                return twin;
            };
            for (size_t i = 0; i < stored.size(); ++i) {
                const auto& entry = stored[i];
                if (!entry.parsed || entry.compute) {
                    continue;
                }
                const auto& k = entry.gkey;
                // What RefreshGraphicsKey's motion test can tell from a key: the scene depth single-sampled, a vertex
                // and (or no) pixel shader only, the motion attachment free, a colour target. (Rect and quad lists
                // draw through helper tessellation shaders made for the ordinary fragment inputs: left to the game.)
                bool candidate = !k.motion_vectors && k.z_format != AmdGpu::DepthBuffer::ZFormat::Invalid &&
                                 k.depth_samples == 1 && !k.patch_control_points && k.stage_hashes[vs_slot] &&
                                 !(k.mrt_mask & (1u << Shader::MotionVectors::Output)) &&
                                 !k.write_masks[Shader::MotionVectors::Output] && k.mrt_mask != 0 &&
                                 entry.gsdata.tcs.empty() && entry.gsdata.tes.empty();
                for (u32 st = 0; candidate && st < MaxShaderStages; ++st) {
                    candidate = !k.stage_hashes[st] || st == vs_slot || st == fs_slot;
                }
                // The twin rule (MotionTwinRule, vk_pipeline_cache.h): only a G-buffer draw's key has a twin; the game
                // asks for no twin outside it (RefreshGraphicsKey), so none is translated or built here either.
                if (candidate && !in_rule(k)) {
                    ++(MotionTwinRuleKeyTarget(k) ? rule_skipped_shader : rule_skipped_target);
                    rule_outside.insert(i);
                    candidate = false;
                }
                if (!candidate || !twin_stage(k.stage_hashes[vs_slot], Shader::HwStage::Vertex) ||
                    (k.stage_hashes[fs_slot] && !twin_stage(k.stage_hashes[fs_slot], Shader::HwStage::Fragment))) {
                    continue;
                }
                candidates.push_back(i);
            }
            // Twins already in the program cache (saved by an earlier start, or made in play); the others are built.
            std::vector<ListedVariant> twin_listed;
            std::vector<TwinStage*> twin_listed_stage;
            u32 twins_known = 0;
            for (auto& twin : twin_stages) {
                Program* owner = twin.base->owner;
                std::optional<size_t> number;
                Shader::StageSpecialization found_spec;
                vk::ShaderModule found_module{};
                {
                    std::shared_lock lk{programs_mutex};
                    const auto it = std::ranges::find(owner->modules, twin.spec, &Program::Module::spec);
                    if (it != owner->modules.end() && it->module) {
                        number = size_t(std::distance(owner->modules.begin(), it));
                        found_spec = it->spec;
                        found_module = it->module;
                    }
                }
                if (!number) {
                    ListedVariant v;
                    v.hash = owner->info.pgm_hash;
                    v.perm = twin.base->perm_idx;
                    v.spec = twin.spec;
                    twin_listed.push_back(std::move(v));
                    twin_listed_stage.push_back(&twin);
                    continue;
                }
                ++twins_known;
                twin.hash = HashCombine(owner->info.pgm_hash, *number);
                if (!by_hash.contains(twin.hash)) {
                    auto& stage = shipped.emplace_back();
                    stage.parsed = true;
                    stage.ready = true;
                    stage.owner = owner;
                    stage.module = found_module;
                    stage.spec = found_spec;
                    stage.perm_idx = *number;
                    stage.fetch_shader = found_spec.fetch_shader_data;
                    by_hash.emplace(twin.hash, &stage);
                }
            }
            // (The stage each hash must be, as the variant ship's read: two shaders can share a hash. U3's vertex
            // shader 000000008e11813d did not get its twin here, the first copy found being U2's pixel shader, so the
            // twin was translated and compiled in play at the London valve room.)
            std::set<u64> twin_wanted;
            std::unordered_map<u64, u32> twin_types;
            for (const auto& v : twin_listed) {
                twin_wanted.insert(v.hash);
                twin_types.try_emplace(v.hash, ShaderTypeOf(v.spec.runtime_info.hw_stage));
            }
            u64 twin_scanned = 0;
            std::unordered_map<u64, std::vector<u32>> twin_registers;
            const auto twin_code = ReadGameShaderCode(twin_wanted, &twin_scanned, &twin_registers, &twin_types);
            const double t_twin_read = elapsed_ms();
            std::atomic<u32> twins_built{0}, twins_failed{0}, twins_progress{0};
            std::vector<std::pair<u64, LoadedStage*>> twin_new_stages;
            BbOverlay::SetShaderPreparation(1, 0, u32(twin_listed.size()));
            ForListedVariants(twin_listed, ship_threads, [&](size_t i, Shader::Backend::Bindings& end) -> bool {
                const auto& v = twin_listed[i];
                BbOverlay::SetShaderPreparation(1, twins_progress.fetch_add(1, std::memory_order_relaxed) + 1,
                                                u32(twin_listed.size()));
                const auto it = twin_code.find(v.hash);
                const auto rit = twin_registers.find(v.hash);
                if (it == twin_code.end() || rit == twin_registers.end()) {
                    twins_failed.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
                std::vector<u32> spv;
                std::unique_ptr<Shader::Info> info;
                Shader::StageSpecialization spec;
                const auto module = BuildListedVariant(v, it->second, rit->second, spv, info, spec, &end);
                if (!info || !module) {
                    twins_failed.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
                Program* program = twin_listed_stage[i]->base->owner;
                size_t number = 0;
                bool existing = false;
                vk::ShaderModule use_module = module;
                {
                    // As in the variant ship: the game appends a new permutation under this claim.
                    AcquireClaim(v.hash);
                    std::unique_lock lk{programs_mutex};
                    auto& modules = program->modules;
                    const auto found = std::ranges::find(modules, spec, &Program::Module::spec);
                    if (found != modules.end() && found->module) {
                        number = size_t(std::distance(modules.begin(), found));
                        use_module = found->module;
                        spec = found->spec;
                        existing = true;
                    } else {
                        number = modules.size();
                        spec.info = &program->info;
                        modules.push_back({module, spec});
                    }
                    lk.unlock();
                    ReleaseClaim(v.hash);
                }
                const u64 perm_hash = HashCombine(v.hash, number);
                if (existing) {
                    device.destroyShaderModule(module);
                } else {
                    if (!Shader::Backend::SPIRV::IsForcedShader(v.hash) && !BbMovieShaderScaled(v.hash) &&
                        !BbNanGuard::BloomClampShader(v.hash) && !BbFocusFix::FocusCentreShader(v.hash)) {
                        RegisterShaderBinary(std::move(spv), v.hash, number);
                    }
                    RegisterShaderMeta(*info, spec.fetch_shader_data, spec, perm_hash, number);
                    twins_built.fetch_add(1, std::memory_order_relaxed);
                }
                std::scoped_lock lk{shipped_mutex};
                auto& stage = shipped.emplace_back();
                stage.parsed = true;
                stage.ready = true;
                stage.owner = program;
                stage.module = use_module;
                stage.spec = spec;
                stage.perm_idx = number;
                stage.fetch_shader = spec.fetch_shader_data;
                twin_new_stages.emplace_back(perm_hash, &stage);
                twin_listed_stage[i]->hash = perm_hash;
                return true;
            });
            for (const auto& [perm_hash, stage] : twin_new_stages) {
                by_hash.emplace(perm_hash, stage);
            }
            // The twin keys (a new one is saved once built), then built like the stored ones, with the twins the
            // cache held already.
            std::unordered_set<GraphicsPipelineKey> have;
            for (const auto& entry : stored) {
                if (entry.parsed && !entry.compute) {
                    have.insert(entry.gkey);
                }
            }
            const size_t first_twin = stored.size();
            std::unordered_map<size_t, u64> twin_key_of; // (BB_TWIN_CANDIDATE_LOG) candidate -> its twin key's hash
            for (const size_t i : candidates) {
                const auto& base = stored[i];
                const auto* vs = twin_of.at(base.gkey.stage_hashes[vs_slot]);
                const u64 fs_base = base.gkey.stage_hashes[fs_slot];
                const auto* fs = fs_base ? twin_of.at(fs_base) : nullptr;
                if (!vs->hash || (fs_base && !fs->hash)) {
                    continue;
                }
                GraphicsPipelineKey key = base.gkey;
                key.stage_hashes[vs_slot] = vs->hash;
                if (fs) {
                    key.stage_hashes[fs_slot] = fs->hash;
                }
                AddMotionAttachment(key);
                twin_key_of.emplace(i, u64(std::hash<GraphicsPipelineKey>{}(key)));
                if (!have.insert(key).second) {
                    continue;
                }
                StoredPipeline twin{};
                twin.parsed = true;
                twin.twin = true;
                twin.derived = true;
                twin.gkey = key;
                twin.gsdata = base.gsdata;
                stored.push_back(std::move(twin));
            }
            // BB_TWIN_CANDIDATE_LOG=<file> (diagnosis, narrowing the prepared twins): every graphics key of the
            // cache, whether it is a candidate (cand=1, with its twin key's hash: the one a draw's twin has), its
            // shaders' program hashes and DescribeTwinKey's fields (the same as BB_TWIN_USAGE_LOG's).
            if (const char* dump = std::getenv("BB_TWIN_CANDIDATE_LOG"); dump && *dump) {
                if (std::FILE* f = std::fopen(dump, "wb")) {
                    const auto pgm = [&](u64 stage_hash) -> u64 {
                        const auto it = by_hash.find(stage_hash);
                        return it != by_hash.end() && it->second->owner ? it->second->owner->info.pgm_hash : 0;
                    };
                    std::fprintf(f, "start\t%lld\tkeys\t%zu\tcandidates\t%zu\n",
                                 static_cast<long long>(std::time(nullptr)), first_twin, candidates.size());
                    for (size_t i = 0; i < first_twin; ++i) {
                        const auto& entry = stored[i];
                        if (!entry.parsed || entry.compute) {
                            continue;
                        }
                        const auto it = twin_key_of.find(i);
                        const auto& k = entry.gkey;
                        // (feature/charmotion-rule: the shaders' resources too, for rules on shader properties:
                        // buffers b, of them written w, images i, samplers s, attributes loaded l and stored o,
                        // discard d, the pixel shader's own target mask m.)
                        const auto describe = [&](u64 stage_hash) -> std::string {
                            const auto sit = by_hash.find(stage_hash);
                            if (sit == by_hash.end() || !sit->second->owner) {
                                return "-";
                            }
                            const auto& info = sit->second->owner->info;
                            u32 written = 0, loads = 0, stores = 0;
                            for (const auto& buffer : info.buffers) {
                                written += buffer.is_written;
                            }
                            for (size_t a = 0; a < Shader::IR::NumAttributes; ++a) {
                                loads += info.loads.flags[a] != 0;
                                stores += info.stores.flags[a] != 0;
                            }
                            // (More for the rule's study: images that are depth-compared D, read at native size N,
                            // arrays A; depth-compare samplers C; image queries Q, gathers G, constant reads R; then
                            // the attributes loaded L= and stored O= by index, IR::Attribute.)
                            u32 img_depth = 0, img_native = 0, img_array = 0, samp_depth = 0;
                            for (const auto& image : info.images) {
                                img_depth += image.is_depth;
                                img_native += image.needs_native;
                                img_array += image.is_array;
                            }
                            for (const auto& sampler : info.samplers) {
                                samp_depth += sampler.is_depth;
                            }
                            std::string attrs = ".L";
                            for (size_t a = 0; a < Shader::IR::NumAttributes; ++a) {
                                if (info.loads.flags[a]) {
                                    attrs += fmt::format("_{}", a);
                                }
                            }
                            attrs += ".O";
                            for (size_t a = 0; a < Shader::IR::NumAttributes; ++a) {
                                if (info.stores.flags[a]) {
                                    attrs += fmt::format("_{}", a);
                                }
                            }
                            // (And of this variant's specialization: sRGB textures S, cubes U.)
                            u32 img_srgb = 0, img_cube = 0;
                            for (const auto& image : sit->second->spec.images) {
                                img_srgb += image.is_srgb;
                                img_cube += image.is_cube;
                            }
                            return fmt::format("b{}.w{}.i{}.s{}.l{}.o{}.d{}.m{:02x}.D{}.N{}.A{}.C{}.Q{}.G{}.R{}.S{}.U{}{}",
                                               info.buffers.size(), written, info.images.size(), info.samplers.size(),
                                               loads, stores, u32(info.has_discard), u32(info.mrt_mask), img_depth,
                                               img_native, img_array, samp_depth, u32(info.has_image_query),
                                               u32(info.has_image_gather), u32(info.has_readconst), img_srgb, img_cube,
                                               attrs);
                        };
                        std::fprintf(f,
                                     "key\tcand=%u\tout=%u\ttwin=%016llx\tstored_twin=%u\tgs=%u\tvs=%016llx\tps=%016llx\t%s"
                                     "\tvsi=%s\tpsi=%s\n",
                                     u32(it != twin_key_of.end()), u32(rule_outside.contains(i)),
                                     static_cast<unsigned long long>(it != twin_key_of.end() ? it->second : 0),
                                     u32(entry.twin), u32(!entry.gsdata.tcs.empty() || !entry.gsdata.tes.empty()),
                                     static_cast<unsigned long long>(pgm(k.stage_hashes[vs_slot])),
                                     static_cast<unsigned long long>(pgm(k.stage_hashes[fs_slot])),
                                     DescribeTwinKey(k).c_str(), describe(k.stage_hashes[vs_slot]).c_str(),
                                     describe(k.stage_hashes[fs_slot]).c_str());
                    }
                    std::fclose(f);
                }
            }
            // The stored twins outside the rule (a cache of a test build before the rule) are never drawn again:
            // not built, and removed from the cache.
            std::atomic<u32> removed_outside{0};
            std::vector<size_t> twin_keys;
            for (size_t i = 0; i < stored.size(); ++i) {
                // (A stored twin whose pixel shader variant is not in the cache cannot be judged by its shader: it
                // is not built anyway.)
                const auto* twin_ps = stored[i].twin && stored[i].parsed ? pixel_shader_of(stored[i].gkey) : nullptr;
                if (stored[i].twin && stored[i].parsed &&
                    (!MotionTwinRuleKeyTarget(stored[i].gkey) || (twin_ps && !in_rule(stored[i].gkey)))) {
                    remove_key(i, removed_outside);
                    stored[i].parsed = false;
                    continue;
                }
                if (stored[i].twin) {
                    twin_keys.push_back(i);
                }
            }
            const double t_twin_built = elapsed_ms();
            const u32 before_twins = num_pipelines.load();
            const u64 misses_before_twins = PipelineBinaries::Compiles();
            BbOverlay::SetShaderPreparation(2, 0, u32(twin_keys.size()));
            std::atomic<u32> twins_done{0};
            building_twins.store(true, std::memory_order_relaxed);
            ParallelFor(twin_keys.size(), ship_threads, [&](size_t j) {
                build_stored(twin_keys[j]);
                BbOverlay::SetShaderPreparation(2, twins_done.fetch_add(1, std::memory_order_relaxed) + 1,
                                                u32(twin_keys.size()));
            });
            building_twins.store(false, std::memory_order_relaxed);
            BbOverlay::SetShaderPreparation(0, 0, 0);
            twins_prepared = twins_prepared || prepare_twins;
            std::printf("Motion twin rule: %zu keys inside the rule get a twin; %u keys outside it are skipped (they could "
                        "be G-buffer draws by their depth and stages, but are not: %u by their pixel shader, the lit "
                        "pass; %u by their target, the blended, colour-only and depth-only passes); %u stored twins "
                        "outside the rule removed\n",
                        candidates.size(), rule_skipped_shader + rule_skipped_target, rule_skipped_shader,
                        rule_skipped_target, removed_outside.load());
            std::printf("Motion twins%s: %zu keys can be G-buffer draws; %zu twin stages (%u in the cache, %zu to "
                        "translate: %u new, %u failed); %zu twin keys (%zu new, %u stored), %u pipelines built (the "
                        "driver compiled %llu); in %.0f ms (code read %.0f ms, translation %.0f ms, pipelines %.0f "
                        "ms)\n",
                        prepare_twins ? "" : " (built again: the driver's cache was cold)", candidates.size(),
                        twin_stages.size(), twins_known, twin_listed.size(), twins_built.load(), twins_failed.load(),
                        twin_keys.size(), stored.size() - first_twin, stored_twins, num_pipelines.load() - before_twins,
                        static_cast<unsigned long long>(PipelineBinaries::Compiles() - misses_before_twins),
                        elapsed_ms() - t_twin, t_twin_read - t_twin, t_twin_built - t_twin_read,
                        elapsed_ms() - t_twin_built);
        }
    }
    // The hold ends: the stored pipelines and the listed variants are ready before the game goes on.
    if (held) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - held_since)
                              .count();
        u32 twins_left = 0; // (not built at this start: not waited for)
        for (const auto& entry : stored) {
            twins_left += entry.twin && !entry.built;
        }
        std::printf("Preparation: the game waited %.0f ms for %zu stored pipelines and the listed variants%s\n", ms,
                    stored.size() - twins_left, held_page ? " (page shown)" : "");
        if (held_page) {
            BbOverlay::SetPreparationScreen(false);
            BbOverlay::SetPreparationRebuild(false);
        } else {
            runtime_freeze_guest(0);
        }
    }
    // 5d. bbport (object motion twins): the twins' stages of a start with the characters' vectors on, behind the game
    // (half the warm-up threads); until they are in, a twin's draw takes its ordinary pipeline and no twin is loaded.
    load_deferred_twin_stages(std::max<u32>(1, threads / 2));

    // 6. bbport (shader variant list, BB_VARIANT_REPLAY=1): variants with translation inputs but no binary are
    // translated from the code in the player's own game files, with the recorded inputs in place of game memory,
    // and kept only when the result matches the stored checksum bit for bit. The game runs meanwhile (the file
    // scan takes seconds); their pipelines are built after them.
    if (replay_variants) {
        const double t_start = elapsed_ms();
        std::set<u64> wanted;
        u32 to_replay = 0;
        for (const auto& stage : stages) {
            if (stage.replay) {
                wanted.insert(stage.pgm_hash);
                ++to_replay;
            }
        }
        u64 files_scanned = 0;
        const auto code = ReadGameShaderCode(wanted, &files_scanned);
        const double t_scan = elapsed_ms();
        std::atomic<u32> matched{0}, differed{0}, no_code{0}, failed{0}, late{0};
        ParallelFor(stages.size(), threads, [&](size_t i) {
            auto& stage = stages[i];
            if (!stage.replay || !stage.owner) {
                return;
            }
            const auto it = code.find(stage.pgm_hash);
            if (it == code.end()) {
                no_code.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            const std::span<const u32> program_code{it->second};
            const Shader::ShaderParams params{
                .user_data = std::span<const u32, Shader::ShaderParams::NumShaderUserData>{
                    stage.inputs.user_data},
                .code = program_code,
                .hash = stage.pgm_hash,
            };
            Shader::Info info{stage.hw_stage, stage.sw_stage, params};
            const std::vector<u32> synth_flat =
                stage.stored_info
                    ? SynthesizeFlatBuffer(*stage.stored_info, stage.spec, stage.flat.size(),
                                           synth_copy_mtype)
                    : std::vector<u32>{};
            const Shader::TranslationReplay replay{stage.stored_info ? &synth_flat : &stage.flat,
                                                   &stage.inputs.reads,
                                                   &stage.spec.fetch_shader_data};
            auto runtime_info = stage.spec.runtime_info;
            auto binding = stage.spec.start;
            static thread_local Shader::Pools replay_pools;
            std::vector<u32> spv;
            sigjmp_buf recover;
            if (sigsetjmp(recover, 0)) {
                runtime_fault_recover = nullptr;
                Shader::t_translation_replay = nullptr;
                failed.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            runtime_fault_recover = &recover;
            Shader::t_translation_replay = &replay;
            const auto module = TranslateModule(info, runtime_info, program_code, stage.perm_idx,
                                                binding, replay_pools, spv);
            Shader::t_translation_replay = nullptr;
            runtime_fault_recover = nullptr;
            if (BinaryChecksum(spv) != stage.checksum) {
                if (module) {
                    device.destroyShaderModule(module);
                }
                if (differed.fetch_add(1, std::memory_order_relaxed) < 8) {
                    LOG_WARNING(Render_Vulkan, "Variant replay of {} shader {:#x} ({}) differs",
                                stage.hw_stage, stage.pgm_hash, stage.perm_idx);
                }
                return;
            }
            matched.fetch_add(1, std::memory_order_relaxed);
            // Saved as if translated in play: the next launch loads it like any stored shader.
            RegisterShaderBinary(std::move(spv), stage.pgm_hash, stage.perm_idx);
            // Into the slot reserved for it, unless the game translated the same permutation meanwhile
            // (it appends those behind the stored ones).
            {
                std::unique_lock lk{programs_mutex};
                auto& modules = stage.owner->modules;
                const auto found = std::ranges::find(modules, stage.spec, &Program::Module::spec);
                if (stage.perm_idx < modules.size() && !modules[stage.perm_idx].module &&
                    (found == modules.end() || !found->module)) {
                    modules[stage.perm_idx] = {module, stage.spec};
                    stage.module = module;
                    stage.ready = true;
                    return;
                }
            }
            late.fetch_add(1, std::memory_order_relaxed);
            device.destroyShaderModule(module);
        });
        std::printf("Variant replay: %u variants without a binary; code for %zu of %zu shaders (%llu "
                    "game files scanned, %.0f ms); %u identical, %u differ, %u without code, %u faulted, %u "
                    "translated by the game first (%.0f ms)\n",
                    to_replay, code.size(), wanted.size(), (unsigned long long)files_scanned,
                    t_scan - t_start, matched.load(), differed.load(), no_code.load(), failed.load(),
                    late.load(), elapsed_ms() - t_scan);
        ParallelFor(stored.size(), threads, build_stored);
    }
    // bbport (object motion twins): the twins step 5c did not build wait for their first draw (vectors on) or are
    // never made (off): not stale.
    u32 twins_waiting = 0;
    for (const auto& entry : stored) {
        twins_waiting += entry.twin && !entry.built;
    }
    const u32 num_total_pipelines = static_cast<u32>(stored.size()) - twins_waiting;
    if (twins_waiting) {
        std::printf("Motion twins: %u stored, not preloaded (%s); %u motion shader variants %s\n", twins_waiting,
                    Shader::MotionVectors::characters ? "each loaded when its draw first comes"
                                                      : "the characters' motion vectors are off",
                    motion_stages_reserved.load(),
                    Shader::MotionVectors::characters ? "loaded behind the game" : "not loaded");
    }
    LOG_INFO(Render, "Preloaded {} pipelines", num_pipelines.load());
    if (num_total_pipelines > num_pipelines.load()) {
        LOG_WARNING(Render, "{} stale pipelines were found. Consider re-generating the cache",
                    num_total_pipelines - num_pipelines.load());
        std::printf("Pipeline cache: not preloaded: %u with a stage not in the cache, %u built by the game first, "
                    "%u refused by the driver, %u with stage bindings that do not line up (left to the game)\n",
                    stale_no_stage.load(), stale_game_first.load(), stale_refused.load(), stale_bindings.load());
    }
    if (removed_stale.load() || removed_unchained.load()) {
        std::printf("Pipeline cache: removed %u stored keys naming a shader of an older cache and %u whose stage "
                    "bindings do not line up\n",
                    removed_stale.load(), removed_unchained.load());
    }
    std::printf("Pipeline cache: preloaded %u of %u pipelines (%u shaders, %u threads) in %.0f ms "
                "(keys %.0f, shaders %.0f, programs %.0f, pipelines %.0f); the game could select from %.0f ms\n",
                num_pipelines.load(), num_total_pipelines, u32(stages.size()), threads, elapsed_ms(),
                t_keys, t_shaders - t_keys, t_programs - t_shaders, elapsed_ms() - t_programs,
                t_ready);
    PipelineBinaries::PrintStats("preload");
    // bbport: preparation is done: the game's frames may go out; a variant list's first launch leaves the
    // "prepared" marker, so later launches load in the background with the corner box only.
    // bbport: a full preparation in play (the page) also saves what it prepared before the game goes on: the ~13,000
    // shader files of a first U3 launch were written behind the game, which ran slowly for a minute or two on an
    // Intel laptop until they were on disk (and every time after clearing the shaders; a restart was smooth).
    // BB_PREP_PAGE_SAVE=0: they are written behind the game, as before.
    // A slow disk (a player's: ~1.1 s per write with 4 writers, 1584 queued = minutes) would keep the page up for
    // that long: the page hands the rest to the background (written behind the game, then at the exit for as long as
    // saving goes on, and what is still missing then is prepared at the next start) only when saving it would take
    // over 5 more minutes at the drive's rate: the rate since the last slow stretch ended (2 s or more of it), or,
    // while the writes are slow (over a second each, or one running that long) and have been for 10 s in all, the
    // rate over the whole saving. A fast drive saves the largest list (U3, ~26,000 files) in 18-25 s. A one-off stall
    // is waited through: 0.3.6.57 judged the first 2 s against a fixed 20 s, and a player's NVMe SSD, whose first
    // four writes were held 3.6 s at once (then 1.4 ms per file), lost the page after 88 of 17,675 files; the fixed
    // 20 s also closed it on any fast drive for a list of over ~14,000 files. The page shows the time left. Without
    // the game running no throttle applies (SetUnthrottled).
    if (prep_screen && ship_list && PageSavesShaders()) {
        const double t_save = elapsed_ms();
        const u32 total = db.PendingWrites();
        const char* handed = nullptr;
        double slow_total = 0.0;
        db.SetUnthrottled(true);
        using Clock = std::chrono::steady_clock;
        const auto save_start = Clock::now();
        auto window = save_start, last = save_start;
        u32 window_saved = 0;
        bool was_slow = false;
        constexpr double limit_s = 300.0;
        // No shader file finished for this long (one write hung in create or rename): the page hands over, whatever
        // the rate says (the rate needs the writes to go on to fall at all).
        constexpr double no_progress_s = 15.0;
        u64 last_completed = db.CompletedWrites();
        auto last_progress = save_start;
        while (db.PendingWrites() != 0) {
            const u32 left = db.PendingWrites();
            const u32 saved = total > left ? total - left : 0;
            BbOverlay::SetShaderPreparation(4, saved, total);
            const auto now = Clock::now();
            if (const u64 completed = db.CompletedWrites(); completed != last_completed) {
                last_completed = completed;
                last_progress = now;
            } else if (std::chrono::duration<double>(now - last_progress).count() >= no_progress_s) {
                handed = "no shader file saved for 15 s";
                break;
            }
            const double slow = db.SlowForSeconds();
            if (slow > 0.0) {
                slow_total += std::chrono::duration<double>(now - last).count();
            } else if (was_slow) {
                window = now; // the rate is measured from the end of a slow stretch on
                window_saved = saved;
            }
            was_slow = slow > 0.0;
            last = now;
            const auto too_long = [&](double from_s, u32 from_saved) {
                const double rate = double(saved - from_saved) / from_s;
                return rate <= 0.0 || double(left) / rate > limit_s;
            };
            if (slow > 0.0) {
                if (const double all = std::chrono::duration<double>(now - save_start).count();
                    slow_total >= 10.0 && too_long(all, 0)) {
                    handed = "the writes are slow: saving the rest would take over 5 minutes";
                    break;
                }
            } else if (const double span = std::chrono::duration<double>(now - window).count();
                       span >= 2.0 && too_long(span, window_saved)) {
                handed = "saving the rest would take over 5 minutes";
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        // bbport (pack flush in steps): saved means on the disk. The writer flushed the pack in steps while it
        // appended (cache_storage.cpp, SyncStepBytes); the last part is flushed here, still under the page, so the
        // prepared marker's own flush right after the page has nothing left to write. (0.3.6.68: the whole first
        // start, ~600 MB, was flushed by the marker behind the game's level load: 15.7 s on a nearly full drive,
        // frames of 8.9 s.) Not when the page handed the rest to the background: the writer goes on in steps.
        double flush_ms = -1.0;
        if (db.PendingWrites() == 0) {
            const double t_flush = elapsed_ms();
            db.Sync();
            flush_ms = elapsed_ms() - t_flush;
        }
        db.SetUnthrottled(false);
        BbOverlay::SetShaderPreparation(0, 0, 0);
        const u32 left = db.PendingWrites();
        std::printf("Preparation: %u of %u shader files saved under the page in %.0f ms", total - std::min(left, total),
                    total, elapsed_ms() - t_save);
        if (flush_ms >= 0.0) {
            std::printf(" (the last flush to the disk %.0f ms of it)", flush_ms);
        }
        if (left) {
            std::printf(" (%s: the rest behind the game)", handed ? handed : "stopped");
        }
        if (slow_total > 0.0) {
            std::printf(" (slow writes for %.1f s of it)", slow_total);
        }
        std::printf("\n");
    }
    if (prep_screen) {
        BbOverlay::SetPreparationScreen(false);
        BbOverlay::SetPreparationSaves(false);
        std::printf("Preparation screen: shown for %.0f ms\n", elapsed_ms());
    }
    if (ship_list) {
        // The marker says the prepared shaders are on disk: in play, the writes still queued are waited for first
        // (behind the game; the marker used to be written at once, and a game closed within seconds lost part of
        // the cache while the next start trusted it). Without a window the process waits for them itself.
        if (prepare_only) {
            std::scoped_lock lk{deferred_marker_mutex};
            deferred_marker = prepared_marker;
            deferred_stamp = prepared_stamp + (twins_prepared ? MotionTwinsStamp : "");
            deferred_marker_announce = true;
        } else {
            // In play: the marker follows once every write queued so far is done, however long that takes (the
            // writes go on behind the game; 0.3.6.57 gave up after 2 minutes and left no marker although the files
            // were all saved later). The exit writes it too, after its own wait (SaveForExit).
            {
                std::scoped_lock lk{deferred_marker_mutex};
                deferred_marker = prepared_marker;
                deferred_stamp = prepared_stamp + (twins_prepared ? MotionTwinsStamp : "");
                deferred_marker_announce = prep_screen;
            }
            if (WriteDeferredPreparedMarker()) {
                std::printf("Preparation: every shader file saved: prepared\n");
            } else {
                std::thread{[] {
                    Common::SetCurrentThreadName("bb:PreparedMarker");
                    auto& storage = Storage::DataBase::Instance();
                    while (!WriteDeferredPreparedMarker()) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        if (!HasDeferredPreparedMarker()) {
                            return;
                        }
                    }
                    std::printf("Preparation: every shader file saved behind the game: prepared (%u writes "
                                "queued now)\n", storage.PendingWrites());
                    std::fflush(stdout);
                }}.detach();
            }
        }
    }
    // Without a window (BB_PREPARE_ONLY) the process saves the cache and ends now.
    BbOverlay::SetPreparationFinished();
    // bbport: BB_GPL_STATS=1 (pipeline library study, docs in the local notes): how many stored graphics
    // pipelines share their stages. Pipelines per distinct stage set = how often a library part is reused.
    if (std::getenv("BB_GPL_STATS")) {
        // stage_hashes is indexed by Shader::SwStage: 0 fragment, 1-2 tessellation, 3 vertex, 4 geometry.
        constexpr size_t fragment = static_cast<size_t>(Shader::SwStage::Fragment);
        std::set<std::array<size_t, MaxShaderStages>> stage_sets, pre_raster_sets;
        std::set<size_t> fragment_stages;
        u32 graphics = 0;
        for (const auto& entry : stored) {
            if (!entry.parsed || entry.compute) {
                continue;
            }
            ++graphics;
            stage_sets.insert(entry.gkey.stage_hashes);
            auto pre_raster = entry.gkey.stage_hashes;
            pre_raster[fragment] = 0;
            pre_raster_sets.insert(pre_raster);
            fragment_stages.insert(entry.gkey.stage_hashes[fragment]);
        }
        std::printf("GPL stats: %u graphics pipelines, %zu distinct stage sets (%.1f pipelines each), %zu "
                    "distinct pre-raster sets, %zu distinct fragment stages\n",
                    graphics, stage_sets.size(),
                    stage_sets.empty() ? 0.0 : double(graphics) / double(stage_sets.size()),
                    pre_raster_sets.size(), fragment_stages.size());
    }
    if (const u32 n = mismatched_binaries.load()) {
        std::printf("Pipeline cache: %u shader binaries did not match their meta: removed, "
                    "translated again when used\n", n);
    }
    // The driver's cache gets the entries this preload had to compile: saved when the driver compiled any pipeline in
    // it meanwhile (its creation feedback: not a hit). Its data's size was the signal before: AMD's never changes
    // (~820 KiB whatever it holds), and an unchanged size says nothing about the content on any driver.
    if (const u64 misses = PipelineBinaries::DriverCacheMisses() - driver_cache_misses_at_start; misses != 0) {
        driver_cache_dirty.fetch_add(1);
        std::printf("Pipeline cache: the driver compiled %llu pipelines in its cache since the start: its data is "
                    "saved\n",
                    static_cast<unsigned long long>(misses));
    }
}

void PipelineCache::Sync() {
    Storage::DataBase::Instance().Close();
}
} // namespace Vulkan

namespace Shader {

// bbport: InfoPersistent field by field. Written as raw memory (sizeof(InfoPersistent)) it carried the unused
// capacity of the resource lists and the padding of every element and field: uninitialised memory, so two
// preparations by the same build wrote different metas for the same translation (12,927 of 12,929 in one test),
// and a save of a meta the cache already held never matched. `io` reads or writes the bytes of one field.
// A new InfoPersistent field has to be added here (the size checks below fail until it is).
static_assert(sizeof(InfoPersistent) == 6368, "InfoPersistent changed: update PersistentFields");
static_assert(sizeof(BufferResource) == 40 && sizeof(ImageResource) == 64 && sizeof(SamplerResource) == 36 &&
                  sizeof(FMaskResource) == 2,
              "a resource changed: update PersistentFields");

template <bool reading, typename Io>
static bool PersistentFields(InfoPersistent& p, Io&& io) {
    const auto fetch = [&](auto& f) {
        io(f.immediates);
        io(f.offsets);
        io(f.load_mask);
    };
    bool ok = true;
    const auto list = [&](auto& v, auto&& element) {
        u32 n = u32(v.size());
        io(n);
        if constexpr (reading) {
            if (n > v.capacity()) {
                ok = false;
                return;
            }
            v.resize(n);
        }
        for (auto& e : v) {
            element(e);
        }
    };
    list(p.buffers, [&](BufferResource& b) {
        fetch(b.sharp_fetch);
        io(b.used_types);
        io(b.buffer_type);
        io(b.is_written);
        io(b.is_formatted);
        io(b.post_op);
        io(b.post_op_dw1_mask);
    });
    list(p.images, [&](ImageResource& m) {
        fetch(m.sharp_fetch);
        io(m.is_depth);
        io(m.is_atomic);
        io(m.is_array);
        io(m.is_written);
        io(m.is_r128);
        io(m.needs_native);
        io(m.constant_mip_index);
        io(m.mip_fallback_mode);
        io(m.post_op);
    });
    list(p.samplers, [&](SamplerResource& s) {
        fetch(s.sharp_fetch);
        io(s.post_op);
        io(s.post_op_tsharp_dw3_off);
        io(s.is_depth);
    });
    list(p.fmasks, [&](FMaskResource& f) { io(f.sharp_idx); });
    io(p.ud_mask.mask);
    io(p.fetch_shader_sgpr_base);
    io(p.shared_memory_scratch_size);
    io(p.pgm_hash);
    io(p.tess_consts_dword_offset);
    io(p.tess_consts_ptr_base);
    io(p.hw_stage);
    io(p.sw_stage);
    io(p.mrt_mask);
    io(p.has_fetch_shader);
    io(p.has_bitwise_xor);
    io(p.uses_dma);
    io(p.cs_split_eligible);
    io(p.vs_step_rate_inputs);
    io(p.vs_step_rate_reads);
    return ok;
}

void Info::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer info{ar};

    PersistentFields<false>(const_cast<Info&>(*this),
                            [&](const auto& field) { info.Write(&field, sizeof(field)); });
    info.Write(flattened_ud_buf);
    srt_info.Serialize(ar);
}

bool Info::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader info{ar};

    if (!PersistentFields<true>(*this, [&](auto& field) { info.Read(&field, sizeof(field)); })) {
        return false;
    }
    info.Read(flattened_ud_buf);

    return srt_info.Deserialize(ar) && !ar.Failed();
}

bool Info::DeserializeRaw(Serialization::Archive& ar) {
    Serialization::Reader info{ar};

    info.Read(this, sizeof(Shader::InfoPersistent));
    // Earlier versions had no step rate record (that byte pair was padding: anything).
    vs_step_rate_inputs = 0;
    vs_step_rate_reads = 0;
    info.Read(flattened_ud_buf);

    return srt_info.DeserializeRaw(ar) && !ar.Failed();
}

void Gcn::FetchShaderData::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer fetch{ar};
    ar.Grow(6 + attributes.size() * sizeof(VertexAttribute));

    fetch.Write(size);
    fetch.Write(vertex_offset_sgpr);
    fetch.Write(instance_offset_sgpr);
    fetch.Write(attributes);
}

bool Gcn::FetchShaderData::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader fetch{ar};

    fetch.Read(size);
    fetch.Read(vertex_offset_sgpr);
    fetch.Read(instance_offset_sgpr);
    fetch.Read(attributes);

    return !ar.Failed();
}

void PersistentSrtInfo::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer srt{ar};

    // bbport: not the walker's address (this session's JIT memory) nor the struct's padding.
    srt.Write(walker_func_size);
    srt.Write(flattened_bufsize_dw);
    if (walker_func_size) {
        srt.Write(reinterpret_cast<void*>(walker_func), walker_func_size);
    }
}

bool PersistentSrtInfo::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader srt{ar};

    srt.Read(walker_func_size);
    srt.Read(flattened_bufsize_dw);
    walker_func = nullptr;
    if (walker_func_size) {
        // bbport: the walker's code is copied from the archive: never more than it holds (a damaged meta).
        if (!ar.Has(walker_func_size)) {
            ar.Fail();
            walker_func_size = 0;
            return false;
        }
        walker_func = RegisterWalkerCode(ar.CurrPtr(), walker_func_size);
        ar.Advance(walker_func_size);
    }

    return !ar.Failed();
}

bool PersistentSrtInfo::DeserializeRaw(Serialization::Archive& ar) {
    Serialization::Reader srt{ar};

    srt.Read(this, sizeof(*this));
    walker_func = nullptr;
    if (walker_func_size) {
        if (!ar.Has(walker_func_size)) {
            ar.Fail();
            walker_func_size = 0;
            return false;
        }
        walker_func = RegisterWalkerCode(ar.CurrPtr(), walker_func_size);
        ar.Advance(walker_func_size);
    }

    return !ar.Failed();
}

void StageSpecialization::Serialize(Serialization::Archive& ar) const {
    Serialization::Writer spec{ar};

    spec.Write(start);
    spec.Write(runtime_info);

    spec.Write(bitset.to_string());

    if (fetch_shader_data) {
        spec.Write(sizeof(*fetch_shader_data));
        fetch_shader_data->Serialize(ar);
    } else {
        spec.Write(size_t{0});
    }

    spec.Write(vs_attribs);
    spec.Write(buffers);
    spec.Write(images);
    spec.Write(fmasks);
    spec.Write(samplers);
}

bool StageSpecialization::Deserialize(Serialization::Archive& ar) {
    Serialization::Reader spec{ar};

    spec.Read(start);
    spec.Read(runtime_info);

    std::string bits{};
    spec.Read(bits);
    // bbport: std::bitset throws on any character but 0 and 1 (a damaged meta): failed instead.
    if (!std::ranges::all_of(bits, [](char c) { return c == '0' || c == '1'; })) {
        ar.Fail();
        return false;
    }
    bitset = std::bitset<MaxStageResources>(bits);

    u64 fetch_data_size{};
    spec.Read(fetch_data_size);

    if (fetch_data_size) {
        Gcn::FetchShaderData fetch_data;
        fetch_data.Deserialize(ar);
        fetch_shader_data = fetch_data;
    }

    spec.Read(vs_attribs);
    spec.Read(buffers);
    spec.Read(images);
    spec.Read(fmasks);
    spec.Read(samplers);

    return !ar.Failed();
}

} // namespace Shader
