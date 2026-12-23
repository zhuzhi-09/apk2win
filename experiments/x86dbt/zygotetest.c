// fork, waitpid and _exit for ZygoteTest.java.
#include <jni.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
JNIEXPORT jint JNICALL Java_ZygoteTest_fork(JNIEnv *e, jclass c) { (void)e; (void)c; return fork(); }
JNIEXPORT jint JNICALL Java_ZygoteTest_waitpid(JNIEnv *e, jclass c, jint p) { (void)e; (void)c; int st = -1; if (waitpid(p, &st, 0) != p) return -1; return st; }
JNIEXPORT void JNICALL Java_ZygoteTest_exit(JNIEnv *e, jclass c, jint r) { (void)e; (void)c; _exit(r); }
