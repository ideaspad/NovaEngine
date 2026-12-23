// Shared storage layout for the writer and the read-only vertex consumer.
struct Point {
    vec2 position;
    float width;
    uint birth;
};
struct Page {
    uint head;
    uint count;
    uint step;
    uint reserved;
    Point points[256];
};
layout(push_constant) uniform History {
    vec2 velocity;
    float limit;
    float side;
    float width;
    float spacing;
    uint capacity;
    uint pointLife;
    uint first;
    uint life;
    uint hz;
    uint keepTail;
    uint target;
    uint reset;
    uint writePage;
} h;
