/* Stce's fixture: a shared library without nsc_entry, refused for it */
#if defined(_WIN32)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
int not_an_engine(void) { return 1; }
