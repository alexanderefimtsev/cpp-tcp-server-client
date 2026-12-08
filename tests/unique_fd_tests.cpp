#include "UniqueFd.hpp"

#include <cerrno>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unistd.h>
#include <utility>
#include <vector>

static_assert(std::is_nothrow_default_constructible_v<UniqueFd>);
static_assert(std::is_nothrow_constructible_v<UniqueFd, int>);
static_assert(!std::is_convertible_v<int, UniqueFd>);
static_assert(!std::is_copy_constructible_v<UniqueFd>);
static_assert(!std::is_copy_assignable_v<UniqueFd>);
static_assert(std::is_nothrow_move_constructible_v<UniqueFd>);
static_assert(std::is_nothrow_move_assignable_v<UniqueFd>);
static_assert(std::is_nothrow_destructible_v<UniqueFd>);
static_assert(!std::is_convertible_v<UniqueFd, bool>);
static_assert(noexcept(std::declval<const UniqueFd&>().get()));
static_assert(noexcept(static_cast<bool>(std::declval<const UniqueFd&>())));
static_assert(noexcept(std::declval<UniqueFd&>().release()));
static_assert(noexcept(std::declval<UniqueFd&>().reset()));
static_assert(noexcept(std::declval<UniqueFd&>().reset(0)));
static_assert(std::is_same_v<decltype(std::declval<const UniqueFd&>().get()), int>);
static_assert(std::is_same_v<decltype(std::declval<UniqueFd&>().release()), int>);
static_assert(std::is_same_v<decltype(std::declval<UniqueFd&>().reset()), void>);
static_assert(std::is_same_v<decltype(std::declval<UniqueFd&>() = std::declval<UniqueFd&&>()), UniqueFd&>);

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr " at line " + std::to_string(__LINE__)); } while (false)

static int open_fd() {
    int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0);
    return fd;
}
static bool is_open(int fd) { return ::fcntl(fd, F_GETFD) != -1; }
static bool is_closed(int fd) {
    errno = 0;
    return ::fcntl(fd, F_GETFD) == -1 && errno == EBADF;
}
static void check_empty(const UniqueFd& fd) {
    CHECK(fd.get() == -1);
    CHECK(!static_cast<bool>(fd));
}

// Цель: проверить пустое состояние и безопасные операции над ним.
static void test_empty() {
    UniqueFd a;
    UniqueFd b(-1);
    check_empty(a); check_empty(b);
    CHECK(a.release() == -1);
    a.reset(); b.reset(-1);
    check_empty(a); check_empty(b);
}
// Цель: проверить владение, get() и автоматическое закрытие деструктором.
static void test_destructor() {
    int raw = open_fd();
    { const UniqueFd fd(raw); CHECK(fd.get() == raw); CHECK(static_cast<bool>(fd)); CHECK(is_open(raw)); }
    CHECK(is_closed(raw));
}
// Цель: проверить освобождение ресурса при раскрутке стека из-за исключения.
static void test_exception_unwind() {
    int raw = open_fd();
    try { UniqueFd fd(raw); throw 42; } catch (int) {}
    CHECK(is_closed(raw));
}
// Цель: проверить передачу владения перемещающим конструктором.
static void test_move_constructor() {
    int raw = open_fd();
    UniqueFd src(raw);
    { UniqueFd dst(std::move(src)); check_empty(src); CHECK(dst.get() == raw); CHECK(is_open(raw)); }
    CHECK(is_closed(raw));
}
// Цель: проверить закрытие прежнего ресурса при перемещающем присваивании.
static void test_move_assignment() {
    int old_fd = open_fd(), new_fd = open_fd();
    { UniqueFd dst(old_fd), src(new_fd); CHECK(&(dst = std::move(src)) == &dst);
      check_empty(src); CHECK(is_closed(old_fd)); CHECK(dst.get() == new_fd); CHECK(is_open(new_fd)); }
    CHECK(is_closed(new_fd));
}
// Цель: проверить перемещение пустого объекта и присваивание пустому объекту.
static void test_move_empty() {
    int raw = open_fd();
    UniqueFd src(raw), dst;
    dst = std::move(src); check_empty(src); CHECK(dst.get() == raw); CHECK(is_open(raw));
    dst = std::move(src); check_empty(dst); CHECK(is_closed(raw));
    UniqueFd third(std::move(src)); check_empty(third); check_empty(src);
}
// Цель: проверить сохранение ресурса при самоперемещающем присваивании.
static void test_self_move() {
    int raw = open_fd();
    { UniqueFd fd(raw); auto& alias = fd; fd = std::move(alias); CHECK(fd.get() == raw); CHECK(is_open(raw)); }
    CHECK(is_closed(raw));
}
// Цель: проверить release(): объект пуст, дескриптор остаётся открытым.
static void test_release() {
    int raw = open_fd();
    { UniqueFd fd(raw); CHECK(fd.release() == raw); check_empty(fd); CHECK(is_open(raw)); }
    CHECK(is_open(raw)); CHECK(::close(raw) == 0);
}
// Цель: проверить reset() с новым ресурсом, тем же ресурсом и пустым значением.
static void test_reset() {
    int first = open_fd(), second = open_fd();
    UniqueFd fd(first); fd.reset(second);
    CHECK(is_closed(first)); CHECK(fd.get() == second); CHECK(is_open(second));
    fd.reset(fd.get()); CHECK(fd.get() == second); CHECK(is_open(second));
    fd.reset(); check_empty(fd); CHECK(is_closed(second));
    fd.reset(); check_empty(fd);
}
// Цель: убедиться, что перемещённый объект не закроет повторно использованный номер FD.
static void test_no_double_close() {
    int raw = open_fd();
    UniqueFd dst;
    { UniqueFd src(raw); dst = std::move(src); dst.reset(); CHECK(is_closed(raw));
      int replacement = open_fd();
      if (replacement != raw) { CHECK(::dup2(replacement, raw) == raw); CHECK(::close(replacement) == 0); }
      CHECK(is_open(raw)); }
    CHECK(is_open(raw)); CHECK(::close(raw) == 0);
}
// Цель: проверить перемещение объектов при перераспределении памяти std::vector.
static void test_vector_reallocation() {
    std::vector<int> raw;
    { std::vector<UniqueFd> items; items.reserve(1);
      for (int i = 0; i < 32; ++i) { int fd = open_fd(); raw.push_back(fd); items.emplace_back(fd); }
      for (std::size_t i = 0; i < raw.size(); ++i) { CHECK(items[i].get() == raw[i]); CHECK(is_open(raw[i])); } }
    for (int fd : raw) CHECK(is_closed(fd));
}
// Цель: проверить сохранение errno при закрытии дескриптора и перемещении.
static void test_errno_preserved() {
    int raw = open_fd();
    { UniqueFd fd(raw); errno = EDOM; }
    CHECK(errno == EDOM); CHECK(is_closed(raw));
    UniqueFd fd(open_fd()); errno = ERANGE; fd.reset(); CHECK(errno == ERANGE);
    UniqueFd a(open_fd()), b(open_fd()); errno = EINVAL; a = std::move(b); CHECK(errno == EINVAL);
}
// Цель: проверить, что нулевой дескриптор считается допустимым и закрывается.
// Выполняется последним: изменяет stdin только отдельного тестового процесса.
static void test_zero_fd() {
    int raw = open_fd();
    if (raw != 0) { CHECK(::dup2(raw, 0) == 0); CHECK(::close(raw) == 0); }
    { UniqueFd fd(0); CHECK(fd.get() == 0); CHECK(static_cast<bool>(fd)); CHECK(is_open(0)); }
    CHECK(is_closed(0));
}

int main() {
    const std::pair<const char*, void(*)()> tests[] = {
        {"empty", test_empty}, {"destructor", test_destructor},
        {"exception_unwind", test_exception_unwind}, {"move_constructor", test_move_constructor},
        {"move_assignment", test_move_assignment}, {"move_empty", test_move_empty},
        {"self_move", test_self_move}, {"release", test_release}, {"reset", test_reset},
        {"no_double_close", test_no_double_close}, {"vector_reallocation", test_vector_reallocation},
        {"errno_preserved", test_errno_preserved}, {"zero_fd", test_zero_fd}
    };
    int passed = 0;
    // При первой ошибке завершаем процесс: ошибочное владение могло повредить его FD.
    for (const auto& test : tests) {
        try { test.second(); ++passed; std::cout << "OK   " << test.first << '\n'; }
        catch (const std::exception& e) { std::cerr << "FAIL " << test.first << ": " << e.what() << '\n'; break; }
    }
    constexpr int total = sizeof(tests) / sizeof(tests[0]);
    std::cout << "Passed " << passed << '/' << total << " tests\n";
    return passed == total ? 0 : 1;
}
