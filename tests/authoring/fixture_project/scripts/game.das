options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + delta * 10
    write_field(host, 7, score)
    return score
}
