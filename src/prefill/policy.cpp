#include "jibe/prefill/policy.hpp"

#include <cstdlib>

#include "jibe/provider/openai/transport.hpp"
#include "jibe/prefill/compose.hpp"
#include "jibe/prefill/gather.hpp"
#include "jibe/provider/selection.hpp"

namespace jibe::prefill {

std::string system_prompt_for(Io io, const provider::Selection& selection,
                              const prefill::Reach& reach, std::string_view pin_key) {
    const bool openai = selection.kind == provider::Kind::OpenAI;

    // Compact prompting is a model/endpoint capability decision, not a
    // provider-brand decision. Keep it for self-hosted servers (Ollama's
    // native API, or an OpenAI-compatible one), where small models
    // benefit from short imperative instructions. "Self-hosted" means a
    // server YOU run -- loopback, a LAN box (192.168.x.x, gpu-box,
    // *.local), a tailnet -- the same rule the window probe uses. It used
    // to be loopback-only, so a llama.cpp/vLLM on another machine fed
    // gpt-oss the long hosted prompt and none of the local action rules
    // (#91).
    if (openai && uses_local_prompt(selection)) {
        const auto c = prefill::apply_profile({}, prefill::Profile::Local);
        return compose({c.identity, c.sections, {}, false, reach},
                       gather_pinned(io, c.sections, pin_key));
    }

    // Every hosted model receives the shared agent/tool/RAG policy plus its
    // provider overlay. Provider adapters only decide how this string is
    // encoded on their wire.
    Composition c{default_config().identity, default_config().sections, {}};
    c.reach = reach;
    return with_overlay(compose(c, gather_pinned(io, c.sections, pin_key)),
                        openai ? "openai" : "anthropic");
}

std::string system_prompt_for(Io io, const provider::Selection& selection,
                              const prefill::Config& config,
                              std::string_view custom_identity,
                              const prefill::Reach& reach,
                              std::string_view pin_key) {
    const Composition c{config.identity, config.sections, custom_identity,
                        !config.tools, reach};
    return with_overlay(compose(c, gather_pinned(io, c.sections, pin_key)),
                        selection.kind == provider::Kind::OpenAI ? "openai" : "anthropic");
}

PrefillPin parse_prefill_pin(const char* env_value) {
    if (env_value == nullptr || *env_value == '\0') return {};
    if (auto p = prefill::parse_profile(env_value)) return {p, {}};
    return {std::nullopt, env_value};
}

const PrefillPin& prefill_pin() noexcept {
    static const PrefillPin pin = parse_prefill_pin(std::getenv("JIBE_PREFILL_PROFILE"));
    return pin;
}

prefill::Config effective_prefill(const prefill::Config& stored) {
    prefill::Config c = stored;
    if (const auto& p = prefill_pin().pinned) c = prefill::apply_profile(c, *p);
    return c;
}

bool uses_local_prompt(const provider::Selection& selection) {
    return provider::runs_locally(selection);
}

bool is_local_model(const provider::Selection& selection, std::string_view model_id) {
    if (!uses_local_prompt(selection)) return false;
    return !(model_id.ends_with("-cloud") || model_id.ends_with(":cloud"));
}

std::string local_prefill_notice(const provider::Selection& selection, std::string_view model_id,
                                 const prefill::Config& effective, bool pinned) {
    if (!is_local_model(selection, model_id)) return {};
    if (prefill::detect_profile(effective) == prefill::Profile::Local) return {};
    std::string name = model_id.empty() ? std::string{"this model"} : std::string{model_id};
    return name + " runs on a local server: the local prefill profile usually performs "
           "best there \xc2\xb7 "
         + (pinned ? std::string{"pinned by JIBE_PREFILL_PROFILE"}
                   : std::string{"Settings \xe2\x86\x92 Prefill \xe2\x86\x92 Profile"});
}

std::string local_system_prompt(Io io, const prefill::Reach& reach) {
    const auto c = prefill::apply_profile({}, prefill::Profile::Local);
    return compose({c.identity, c.sections, {}, false, reach},
                   gather(io, c.sections));
}

} // namespace jibe::prefill
