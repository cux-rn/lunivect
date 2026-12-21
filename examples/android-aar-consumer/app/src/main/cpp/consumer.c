#include <jni.h>
#include <lunivect/core.h>
#include <stdint.h>

JNIEXPORT jint JNICALL
Java_org_lunivect_consumer_ConsumerActivity_nativeProbeLunivect(JNIEnv *env, jclass cls)
{
    LnvContext *ctx = NULL;
    uint32_t ver = lnv_version();
    (void)env;
    (void)cls;
    if (ver != LNV_VERSION) return -1;
    if (lnv_context_create(NULL, &ctx) != LNV_OK) return -2;
    lnv_context_destroy(ctx);
    return (jint)ver;
}
