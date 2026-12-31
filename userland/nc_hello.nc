mod nc_hello

#[no_heap]
fn main() -> i64 uses [IO] {
    print("Hello from Nomancry on NC-OS Ring-3!")
    let a: i64 = 19
    let b: i64 = 23
    let sum: i64 = a + b
    print_i64(sum)
    let pid: i64 = nc_sys_getpid()
    print_i64(pid)
    let up: i64 = nc_sys_uptime()
    print_i64(up)
    return 0
}
