/* The install tests deliberately reject symlinked path components. Darwin
 * makes /tmp a symlink, so start at the actual directory there. */
#ifdef __APPLE__
#define STEAM_TEST_TMP "/private/tmp/"
#else
#define STEAM_TEST_TMP "/tmp/"
#endif
