// Authored gameplay script body for WIRE-07.
// Contains ZERO hardcoded numeric stableFieldIds: every field ID and enum value
// is supplied by the generated prologue emitted directly from das_bindings.hpp.

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, gen_field_score(), 0l)
    define_int(layout, gen_field_hp(), 100l)
    define_int(layout, gen_field_combo(), 1l)
    define_bool(layout, gen_field_alive(), true)
    define_bool(layout, gen_field_shield(), false)
    define_int(layout, gen_field_bonus(), 5l)
}

[export]
def click(var draft : ReloadState; encodedAction : int) : int {
    // Generated C API / ClassDB property-setter opcodes routed into real daScript state.
    if (encodedAction >= 10000 && encodedAction < 20000) {
        let v = int64(encodedAction - 10000)
        write_int(draft, gen_field_bonus(), v)
        return int(v)
    }
    if (encodedAction >= 20000 && encodedAction < 30000) {
        let v = int64(encodedAction - 20000)
        write_int(draft, gen_field_score(), v)
        return int(v)
    }
    if (encodedAction >= 30000 && encodedAction < 40000) {
        let v = int64(encodedAction - 30000)
        write_int(draft, gen_field_hp(), v)
        write_bool(draft, gen_field_alive(), v > 0l)
        return int(v)
    }
    if (encodedAction >= 40000 && encodedAction < 50000) {
        let v = int64(encodedAction - 40000)
        write_int(draft, gen_field_combo(), v)
        return int(v)
    }
    if (encodedAction == 50000 || encodedAction == 50001) {
        let v = (encodedAction == 50001)
        write_bool(draft, gen_field_shield(), v)
        return v ? 1 : 0
    }
    if (encodedAction == 60000 || encodedAction == 60001) {
        let v = (encodedAction == 60001)
        write_bool(draft, gen_field_alive(), v)
        return v ? 1 : 0
    }

    var mode = gen_enum_ActionMode_Normal()
    var step = 1l
    if (encodedAction >= 2000) {
        mode = gen_enum_ActionMode_Boost()
        step = int64(encodedAction - 2000)
    } elif (encodedAction >= 1000) {
        mode = gen_enum_ActionMode_Normal()
        step = int64(encodedAction - 1000)
    } elif (encodedAction <= -1000) {
        mode = gen_enum_ActionMode_Penalty()
        step = int64((-encodedAction) - 1000)
    } else {
        step = int64(encodedAction)
    }

    var score = read_int(draft, gen_field_score())
    var hp = read_int(draft, gen_field_hp())
    var combo = read_int(draft, gen_field_combo())
    var shield = read_bool(draft, gen_field_shield())
    let bonus = read_int(draft, gen_field_bonus())

    if (mode == gen_enum_ActionMode_Normal()) {
        score = score + (10l + bonus) * step
        hp = hp - 15l * step
        if (hp < 0l) {
            hp = 0l
        }
        combo = combo + step
        shield = (combo % 2l) == 0l
    } elif (mode == gen_enum_ActionMode_Boost()) {
        score = score + (25l + bonus * 2l) * step
        hp = hp - 10l * step
        if (hp < 0l) {
            hp = 0l
        }
        combo = combo + 2l * step
        shield = true
    } else {
        score = score - 5l * step
        if (score < 0l) {
            score = 0l
        }
        hp = hp - 50l * step
        if (hp < 0l) {
            hp = 0l
        }
        combo = 0l
        shield = false
    }

    let alive = hp > 0l
    write_int(draft, gen_field_score(), score)
    write_int(draft, gen_field_hp(), hp)
    write_int(draft, gen_field_combo(), combo)
    write_bool(draft, gen_field_alive(), alive)
    write_bool(draft, gen_field_shield(), shield)
    return int(score)
}
