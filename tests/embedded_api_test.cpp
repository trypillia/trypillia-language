#include "trypillia_embedded.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct GpioSimState
{
    int pins[40] = {0};
    int writes = 0;
};

static void testPrintCallback(const char *text, void *userData)
{
    auto *lines = static_cast<std::vector<std::string> *>(userData);
    lines->emplace_back(text ? text : "");
}

static trypillia_val_t nativeGpioWrite(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    if (argc != 2 || argv[0].type != TRYPILLIA_VAL_NUMBER || argv[1].type != TRYPILLIA_VAL_NUMBER)
        return trypillia_val_bool(0);

    auto *gpio = static_cast<GpioSimState *>(userData);
    int pin = static_cast<int>(argv[0].as.number);
    int val = static_cast<int>(argv[1].as.number);
    if (pin < 0 || pin >= 40)
        return trypillia_val_bool(0);

    gpio->pins[pin] = val ? 1 : 0;
    gpio->writes++;
    return trypillia_val_bool(1);
}

static trypillia_val_t nativeGpioRead(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    if (argc != 1 || argv[0].type != TRYPILLIA_VAL_NUMBER)
        return trypillia_val_nil();

    auto *gpio = static_cast<GpioSimState *>(userData);
    int pin = static_cast<int>(argv[0].as.number);
    if (pin < 0 || pin >= 40)
        return trypillia_val_nil();

    return trypillia_val_number(static_cast<double>(gpio->pins[pin]));
}

static trypillia_val_t nativeEchoGreeting(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    (void)userData;
    static std::string buf;
    if (argc != 1 || argv[0].type != TRYPILLIA_VAL_STRING)
        return trypillia_val_string("");
    buf = std::string("hi:") + argv[0].as.string;
    return trypillia_val_string(buf.c_str());
}

int main()
{
    // 1. Core language features: closures, recursion, classes, lists, maps, Math, JSON, String, Random, Promise
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);

    std::vector<std::string> printed;
    trypillia_set_print_callback(vm, testPrintCallback, &printed);

    GpioSimState gpio;
    assert(trypillia_register_native(vm, "gpio_write", 2, nativeGpioWrite, &gpio) == TRYPILLIA_OK);
    assert(trypillia_register_native(vm, "gpio_read", 1, nativeGpioRead, &gpio) == TRYPILLIA_OK);
    assert(trypillia_register_native(vm, "echo_greeting", 1, nativeEchoGreeting, nullptr) == TRYPILLIA_OK);

    const char *script = R"(
        fn fib(n) {
            if (n <= 1) return n;
            return fib(n - 1) + fib(n - 2);
        }

        fn makeAdder(x) {
            return fn(y) { return x + y; };
        }

        class Counter {
            let val;
            fn init(start) {
                this.val = start;
            }
            fn inc(step) {
                this.val = this.val + step;
                return this.val;
            }
        }

        let add5 = makeAdder(5);
        let c = Counter(10);
        let arr = [1, 2, 3];
        arr.push(4);
        let encoded = Json.stringify({"ok": true, "n": 42});
        let obj = Json.parse(encoded);
        let randVal = Random.int(1, 10);

        gpio_write(2, 1);
        let level = gpio_read(2);

        print("fib", fib(10));
        print("adder", add5(7));
        print("counter", c.inc(5));
        print("math", Math.cos(0));
        print("json", Json.stringify({"sum": arr.length(), "n": obj["n"]}));
        print("gpio", level, echo_greeting("esp32"));
        print("random_valid", randVal >= 1 && randVal <= 10);
    )";

    trypillia_status_t st = trypillia_eval(vm, script, "test_embedded.try");
    if (st != TRYPILLIA_OK)
    {
        std::fprintf(stderr, "Eval failed: %s\n", trypillia_last_error(vm));
        return 1;
    }

    assert(gpio.pins[2] == 1);
    assert(gpio.writes == 1);
    assert(printed.size() == 7);
    assert(printed[0] == "fib 55");
    assert(printed[1] == "adder 12");
    assert(printed[2] == "counter 15");
    assert(printed[3] == "math 1");
    assert(printed[5] == "gpio 1 hi:esp32");
    assert(printed[6] == "random_valid true");
    assert(printed[4].find("\"sum\":4") != std::string::npos || printed[4].find("\"sum\": 4") != std::string::npos);

    // 2. Persistent global state across multiple eval calls
    st = trypillia_eval(vm, "gpio_write(2, 0); print(\"counter2\", c.inc(3));", "eval2.try");
    assert(st == TRYPILLIA_OK);
    assert(gpio.pins[2] == 0);
    assert(gpio.writes == 2);
    assert(printed.back() == "counter2 18");

    // 3. Compile to bytecode and execute in a fresh VM
    uint8_t *bytecode = nullptr;
    size_t bytecodeSize = 0;
    const char *bcSource = R"(
        fn doubleIt(x) { return x * 2; }
        print("bc_result", doubleIt(21));
    )";
    assert(trypillia_compile_to_bytecode(vm, bcSource, "bc.try", &bytecode, &bytecodeSize) == TRYPILLIA_OK);
    assert(bytecode != nullptr && bytecodeSize > 8);

    trypillia_vm_t *vm2 = trypillia_vm_create();
    assert(vm2 != nullptr);
    std::vector<std::string> printed2;
    trypillia_set_print_callback(vm2, testPrintCallback, &printed2);
    assert(trypillia_exec_bytecode(vm2, bytecode, bytecodeSize) == TRYPILLIA_OK);
    assert(printed2.size() == 1 && printed2[0] == "bc_result 42");
    trypillia_free_bytecode(bytecode);
    trypillia_vm_destroy(vm2);

    // 4. Error handling: compile error and runtime stack overflow (no crash)
    assert(trypillia_eval(vm, "let x = unknownSymbol + 1;", "bad.try") == TRYPILLIA_ERR_COMPILE);
    assert(std::strlen(trypillia_last_error(vm)) > 0);

    trypillia_status_t ovSt = trypillia_eval(vm, "fn boom(n) { return boom(n + 1); } boom(0);", "overflow.try");
    assert(ovSt == TRYPILLIA_ERR_RUNTIME);

    // 5. Corrupt bytecode rejection
    const uint8_t badBytes[6] = {'B', 'A', 'D', '0', 1, 0};
    assert(trypillia_exec_bytecode(vm, badBytes, sizeof(badBytes)) == TRYPILLIA_ERR_BYTECODE);

    // 6. GC collection and cleanup
    trypillia_gc_collect(vm);
    assert(trypillia_bytes_allocated(vm) == 0);
    trypillia_vm_destroy(vm);

    std::printf("embedded_api_test passed!\n");
    return 0;
}
