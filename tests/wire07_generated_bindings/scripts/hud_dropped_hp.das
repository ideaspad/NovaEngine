// Negative control script: omits required persisted field `hp` (stableFieldId=1002).
// Used to verify compatibility rejection while keeping old generated bindings running.

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, gen_field_score(), 0l)
    define_int(layout, gen_field_combo(), 1l)
    define_bool(layout, gen_field_alive(), true)
    define_bool(layout, gen_field_shield(), false)
    define_int(layout, gen_field_bonus(), 5l)
}

[export]
def click(var draft : ReloadState; encodedAction : int) : int {
    let score = read_int(draft, gen_field_score()) + int64(encodedAction)
    write_int(draft, gen_field_score(), score)
    return int(score)
}
