options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 4294967303ul, 5l)
    define_bool(layout, 7ul, false)
    define_int(layout, 11ul, 100l)
    define_bool(layout, 19ul, true)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    write_bool(draft, 7ul, !read_bool(draft, 7ul))
    return delta
}
