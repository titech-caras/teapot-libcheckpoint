/* ASan's preinit calls these functions, because the program exports them. */
#include <pthread.h>
#include <stdint.h>
#include <unistd.h>
extern void early_checkpoint_probe(void);
unsigned char early_callback_marker;
static unsigned keys;
static void *values[1024];
int pthread_key_create(pthread_key_t *key, void (*destructor)(void *)) {
    (void)destructor;
    early_checkpoint_probe();
    if (keys >= 1024) return 11;
    *key = keys++;
    return 0;
}
int pthread_setspecific(pthread_key_t key, const void *value) {
    early_checkpoint_probe();
    if (key >= 1024) return 22;
    values[key] = (void *)value;
    return 0;
}
void *pthread_getspecific(pthread_key_t key) {
    early_checkpoint_probe();
    return key < 1024 ? values[key] : 0;
}
int main(void) {
    if (!keys) return 1; /* The real ASan preinit must call our export. */
    pthread_key_t key;
    if (pthread_key_create(&key, 0)) return 2;
    if (pthread_setspecific(key, (void *)23)) return 3;
    if (pthread_getspecific(key) != (void *)23) return 4;
    return write(1, "early ASan callback passed\n", 26) != 26;
}
