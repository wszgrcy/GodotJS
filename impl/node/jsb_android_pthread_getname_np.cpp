#if defined(__ANDROID__) && __ANDROID_API__ < 33

// Node 自带的 libuv 会调 pthread_getname_np 读线程名，而这个函数是 Android 13（API 33）
// 才进系统 libc 的。Godot 的 Android 模板要能在 API 24 的机器上跑，编译时用的是 API 24
// 的 libc，链接就停在这一个符号上（libuv 是整包收进链接的，绕不过去）。
//
// 这里补一份等价实现。线程名不在 libc 里，而在内核的 /proc/self/task/<线程号>/comm，
// 这条路所有 Android 版本都有，所以这份实现在老机器和新机器上表现一致。
//
// 只在 API 33 以下编译：更高的目标上系统 libc 自己有这个函数，不该再多插一份。

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <sys/types.h>

extern "C" int pthread_getname_np(pthread_t thread, char *name, size_t name_length) {
	if (name == nullptr || name_length == 0) {
		return EINVAL;
	}

	// pthread_gettid_np 从 API 21 起就有，比我们要补的这个晚不了多少。
	pid_t thread_id = pthread_gettid_np(thread);
	if (thread_id <= 0) {
		return EINVAL;
	}

	char path[64];
	snprintf(path, sizeof(path), "/proc/self/task/%d/comm", (int) thread_id);

	FILE *file = fopen(path, "r");
	if (file == nullptr) {
		return errno != 0 ? errno : EINVAL;
	}

	char *read = fgets(name, (int) name_length, file);
	fclose(file);

	if (read == nullptr) {
		return errno != 0 ? errno : EINVAL;
	}

	// comm 里那行末尾带换行，libc 自己那份也是去掉换行再返回的。
	name[strcspn(name, "\n")] = '\0';
	return 0;
}

#endif
