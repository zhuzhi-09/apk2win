#include <jni.h>
#include <stdio.h>
#include <sys/system_properties.h>
#include <sys/utsname.h>
JNIEXPORT jstring JNICALL Java_x86dbt_abi_Main_fromLibrary(JNIEnv *e, jclass c) {
    char b[600], p[92] = "", l[92] = "", a[92] = ""; struct utsname u; uname(&u);
    __system_property_get("ro.product.cpu.abi", p); __system_property_get("ro.product.cpu.abilist", l); __system_property_get("ro.arch", a);
    snprintf(b, sizeof b, "uname %s; ro.product.cpu.abi %s; abilist %s", u.machine, p, l);
    return (*e)->NewStringUTF(e, b);
}
