// The library's initializer. It lives in its own file, which build.sh links LAST: initializers
// run in link order, and Startup() uses globals of the other files (the define registry, the
// pack name, the list of edited pages) whose own constructors must have run first. Run earlier,
// it would fill them in only for those constructors to empty them again.
namespace hai {
void Startup();
}

__attribute__((constructor)) static void HaiEntry() { hai::Startup(); }
