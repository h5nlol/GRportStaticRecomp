/* JNI glue for com.gravityport.app.GameImporter (loaded in the launcher process as libgrimport.so) */
#include <jni.h>
#include <string.h>
#include <unistd.h>
#include <android/log.h>
#include "gr_import.h"

typedef struct { JNIEnv *env; jobject listener; jmethodID mid; int fd; } Jctx;

static char g_msg[512] = "";

static int rd(void *ctx, uint64_t off, void *buf, size_t n) {
    int fd = ((Jctx *)ctx)->fd;
    uint8_t *p = (uint8_t *)buf;
    while (n) {
        ssize_t r = pread64(fd, p, n, (off64_t)off);
        if (r <= 0) return -1;
        p += r; off += (uint64_t)r; n -= (size_t)r;
    }
    return 0;
}

static int prog(void *ud, int phase, uint64_t done, uint64_t total, const char *item) {
    Jctx *j = (Jctx *)ud;
    JNIEnv *env = j->env;
    jstring s = (*env)->NewStringUTF(env, item ? item : "");
    jboolean cancel = (*env)->CallBooleanMethod(env, j->listener, j->mid, (jint)phase, (jlong)done, (jlong)total, s);
    (*env)->DeleteLocalRef(env, s);
    if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); return 1; }
    return cancel ? 1 : 0;
}

JNIEXPORT jint JNICALL Java_com_gravityport_app_GameImporter_nativeImport(JNIEnv *env, jclass cls, jint fd, jlong size, jstring zrif,
                                                                         jbyteArray rif, jstring dest, jobject listener) {
    (void)cls;
    Jctx j; j.env = env; j.listener = listener; j.fd = fd;
    jclass lc = (*env)->GetObjectClass(env, listener);
    j.mid = (*env)->GetMethodID(env, lc, "onProgress", "(IJJLjava/lang/String;)Z");
    GrImportParams p; memset(&p, 0, sizeof p);
    p.src.read = rd; p.src.ctx = &j; p.src.size = (uint64_t)size;
    const char *zs = zrif ? (*env)->GetStringUTFChars(env, zrif, NULL) : NULL;
    const char *ds = (*env)->GetStringUTFChars(env, dest, NULL);
    jbyte *rb = NULL; jsize rl = 0;
    if (rif) { rl = (*env)->GetArrayLength(env, rif); rb = (*env)->GetByteArrayElements(env, rif, NULL); }
    p.zrif = (zs && *zs) ? zs : NULL;
    p.rif = (const uint8_t *)rb; p.rif_len = (size_t)rl;
    p.dest_root = ds; p.progress = prog; p.ud = &j;
    int rc = gr_import_run(&p, g_msg, sizeof g_msg);
    __android_log_print(ANDROID_LOG_INFO, "GravityImport", "import finished: %d (%s)", rc, g_msg);
    if (rb) (*env)->ReleaseByteArrayElements(env, rif, rb, JNI_ABORT);
    if (zs) (*env)->ReleaseStringUTFChars(env, zrif, zs);
    (*env)->ReleaseStringUTFChars(env, dest, ds);
    return rc;
}

JNIEXPORT jstring JNICALL Java_com_gravityport_app_GameImporter_nativeMessage(JNIEnv *env, jclass cls) {
    (void)cls;
    return (*env)->NewStringUTF(env, g_msg);
}

JNIEXPORT jboolean JNICALL Java_com_gravityport_app_GameImporter_nativeIsComplete(JNIEnv *env, jclass cls, jstring dest) {
    (void)cls;
    const char *ds = (*env)->GetStringUTFChars(env, dest, NULL);
    int r = gr_import_is_complete(ds);
    (*env)->ReleaseStringUTFChars(env, dest, ds);
    return r ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL Java_com_gravityport_app_GameImporter_nativeDelete(JNIEnv *env, jclass cls, jstring dest) {
    (void)cls;
    const char *ds = (*env)->GetStringUTFChars(env, dest, NULL);
    int r = gr_import_delete_game(ds);
    (*env)->ReleaseStringUTFChars(env, dest, ds);
    return r;
}
