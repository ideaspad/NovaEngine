// Non-deterministic builtin buried in transitive include on line 3.
static const float kGuard = 1.0;
// Next line triggers volatile check:
static const char* kStamp = __TIMESTAMP__;
