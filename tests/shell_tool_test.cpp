// shell_tool_test -- what a shell call means once decoded (jibe/tool/shell/args.hpp).
// The pure result pieces (cut, status line, env) are checked at compile time
// in src/tool/shell/laws.cpp.
#include "agtest.hpp"

#include "jibe/tool/shell/args.hpp"

#include <nlohmann/json.hpp>

using json = nlohmann::json;
namespace sh = jibe::tools::shell;
using namespace std::chrono_literals;

namespace {

sh::Run run_of(const json& j) {
    auto a = sh::parse(j);
    REQUIRE_MESSAGE(a.has_value(), (a ? std::string{} : a.error()));
    const auto* r = std::get_if<sh::Run>(&*a);
    REQUIRE(r != nullptr);
    return *r;
}

std::string error_of(const json& j) {
    auto a = sh::parse(j);
    REQUIRE_FALSE(a.has_value());
    return a.error();
}

}  // namespace

TEST_CASE("shell args: a command with the defaults") {
    CHECK((run_of({{"command", "ls -la"}}) == sh::Run{"ls -la", "", sh::kDefaultTimeout, false}));
}

TEST_CASE("shell args: names other harnesses train on") {
    CHECK(run_of({{"command", "make"}, {"workdir", "build"}}).cd == "build");
    CHECK(run_of({{"command", "make"}, {"dir_path", "build"}}).cd == "build");
    CHECK(run_of({{"command", "make"}, {"run_in_background", true}}).background);
    CHECK(run_of({{"command", "make"}, {"is_background", "true"}}).background);
    CHECK(run_of({{"command", "make"}, {"timeout_ms", 5000}}).timeout == 5s);
    // An argv list runs as one sh command line, each word kept whole.
    CHECK(run_of({{"command", {"bash", "-lc", "echo 'a b'"}}}).command
          == "bash -lc 'echo '\\''a b'\\'''");
}

TEST_CASE("shell args: the timeout is clamped, never refused") {
    CHECK(run_of({{"command", "x"}, {"timeout", 30}}).timeout == 30s);
    CHECK(run_of({{"command", "x"}, {"timeout", "45"}}).timeout == 45s);
    CHECK(run_of({{"command", "x"}, {"timeout", 1.2}}).timeout == 2s);
    CHECK(run_of({{"command", "x"}, {"timeout", 9999}}).timeout == sh::kMaxTimeout);
    CHECK(run_of({{"command", "x"}, {"timeout", 0}}).timeout == sh::kDefaultTimeout);
    CHECK(run_of({{"command", "x"}, {"timeout", -5}}).timeout == sh::kDefaultTimeout);
    CHECK(run_of({{"command", "x"}, {"timeout", "soon"}}).timeout == sh::kDefaultTimeout);
    // seconds win over milliseconds when both are sent
    CHECK(run_of({{"command", "x"}, {"timeout", 7}, {"timeout_ms", 90000}}).timeout == 7s);
}

TEST_CASE("shell args: stop takes a job number") {
    auto a = sh::parse({{"stop", 3}});
    REQUIRE(a.has_value());
    CHECK(*a == sh::Args{sh::Stop{3}});
    CHECK(sh::parse({{"stop", "4"}}).value_or(sh::Args{}) == sh::Args{sh::Stop{4}});
    CHECK(error_of({{"stop", 0}}).find("`stop`") != std::string::npos);
    CHECK(error_of({{"stop", 2.5}}).find("`stop`") != std::string::npos);
    CHECK(error_of({{"stop", "job"}}).find("`stop`") != std::string::npos);
}

TEST_CASE("shell args: what is refused names only shell's own arguments") {
    CHECK(error_of(json::object()).find("`command`") != std::string::npos);
    CHECK(error_of({{"command", "  \n"}}).find("`command` is empty") != std::string::npos);
    CHECK(error_of({{"command", "ls"}, {"stop", 1}}).find("not both") != std::string::npos);
    CHECK_FALSE(sh::parse(json::array()).has_value());
}
