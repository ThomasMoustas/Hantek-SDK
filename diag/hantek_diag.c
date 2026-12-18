/*
 * hantek_diag.exe - checks a Hantek 6022BL / 6022BE setup on Windows without
 * MATLAB and writes hantek_report_<date>_<time>.txt for troubleshooting.
 *
 * Keep it in the repository folder (next to HantekWrapper.dll,
 * HantekProxy.exe, HTMarch.dll and the libusb\ folder) and double-click it,
 * or run:  hantek_diag.exe [--sdk] [--libusb] [--simulate] [--no-pause]
 *
 * Without options it tests whichever path the scope's current driver allows:
 *   Hantek driver -> SDK path:    HantekWrapper.dll -> HantekProxy.exe -> HTMarch.dll
 *   WinUSB driver -> libusb path: libusb\HantekUSB.dll
 * --sdk / --libusb force a test, --simulate runs the libusb test on
 * simulated data (no scope needed).
 *
 * Build: diag/build_diag.sh
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

#define DIAG_VERSION "1"
#define SDK_LEN 100000          /* samples per SDK capture */
#define BLOCK_LEN 1000000       /* samples of the libusb block read */
#define CHUNK 1048576           /* libusb streaming read size */
#define STREAM_SECONDS 3

static FILE *g_report;
static wchar_t g_dir[MAX_PATH];
static int g_cal_ok;
static short g_cal[32];

/* ------------------------------------------------------------------ output */

static void out(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	if (g_report) {
		va_start(ap, fmt);
		vfprintf(g_report, fmt, ap);
		va_end(ap);
		fflush(g_report);
	}
}

/* UTF-8 copy of a wide string (rotating static buffers). */
static const char *u8(const wchar_t *w)
{
	static char buf[4][1024];
	static int k;
	char *b = buf[k++ % 4];

	if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, b, sizeof(buf[0]), NULL, NULL))
		b[0] = 0;
	return b;
}

static void path_of(const wchar_t *rel, wchar_t *out_path)
{
	_snwprintf(out_path, MAX_PATH, L"%ls\\%ls", g_dir, rel);
	out_path[MAX_PATH - 1] = 0;
}

static double now_s(void)
{
	LARGE_INTEGER f, c;

	QueryPerformanceFrequency(&f);
	QueryPerformanceCounter(&c);
	return (double)c.QuadPart / (double)f.QuadPart;
}

/* ---------------------------------------------------------------- analysis */

struct stats {
	int min, max, clipped;
	double mean, std, freq, duty;
};

/* Min/max/mean/std, samples at the ADC limits, and for a signal with a clear
 * swing its frequency (rising crossings of the mid level, with hysteresis). */
static void analyze(const int *x, int n, double rate, struct stats *s)
{
	double sum = 0, sum2 = 0, mid, hyst;
	int i, above, edges = 0, first = -1, last = -1, high = 0;

	memset(s, 0, sizeof(*s));
	if (n <= 0)
		return;
	s->min = s->max = x[0];
	for (i = 0; i < n; i++) {
		if (x[i] < s->min) s->min = x[i];
		if (x[i] > s->max) s->max = x[i];
		if (x[i] <= 0 || x[i] >= 255) s->clipped++;
		sum += x[i];
		sum2 += (double)x[i] * x[i];
	}
	s->mean = sum / n;
	s->std = sqrt(fabs(sum2 / n - s->mean * s->mean));
	if (s->max - s->min < 10)
		return; /* no clear swing: DC or noise */
	mid = (s->min + s->max) / 2.0;
	hyst = (s->max - s->min) / 10.0;
	above = x[0] > mid;
	for (i = 0; i < n; i++) {
		if (x[i] > mid)
			high++;
		if (!above && x[i] > mid + hyst) {
			above = 1;
			if (first < 0)
				first = i;
			last = i;
			edges++;
		} else if (above && x[i] < mid - hyst) {
			above = 0;
		}
	}
	s->duty = (double)high / n;
	if (edges >= 2 && last > first)
		s->freq = (edges - 1) * rate / (last - first);
}

static void print_channel(const char *name, const struct stats *s, double zero, int gain)
{
	out("      %s raw %3d..%3d  mean %6.2f  std %5.2f  -> mean %+.3f V (zero %.1f, gain %d)",
		name, s->min, s->max, s->mean, s->std, (s->mean - zero) / (25.0 * gain), zero, gain);
	if (s->freq > 0)
		out(", periodic %.1f Hz, %.0f%% high", s->freq, 100 * s->duty);
	if (s->clipped)
		out(", %d samples CLIPPED", s->clipped);
	out("\n");
}

/* Zero level for gain 1 (nVoltDIV 5) from the factory calibration. */
static double cal_zero(int ch, int high_speed)
{
	int z;

	if (!g_cal_ok)
		return 128;
	z = g_cal[16 * high_speed + 2 * 5 + ch];
	return z >= 96 && z <= 160 ? z : 128;
}

static void write_csv(const wchar_t *name, const int *a, const int *b, int n)
{
	wchar_t p[MAX_PATH];
	FILE *f;
	int i;

	path_of(name, p);
	f = _wfopen(p, L"w");
	if (!f) {
		out("    (could not write %s)\n", u8(name));
		return;
	}
	fprintf(f, "index,ch1,ch2\n");
	for (i = 0; i < n; i++)
		fprintf(f, "%d,%d,%d\n", i, a[i], b[i]);
	fclose(f);
	out("    First %d samples saved to %s\n", n, u8(name));
}

static void print_excerpt(const int *a, const int *b)
{
	int i;

	out("    First 32 samples CH1:");
	for (i = 0; i < 32; i++)
		out(" %d", a[i]);
	out("\n    First 32 samples CH2:");
	for (i = 0; i < 32; i++)
		out(" %d", b[i]);
	out("\n");
}

/* ------------------------------------------------------------------ system */

static void check_file(const wchar_t *rel)
{
	wchar_t p[MAX_PATH];
	WIN32_FILE_ATTRIBUTE_DATA a;

	path_of(rel, p);
	if (GetFileAttributesExW(p, GetFileExInfoStandard, &a))
		out("  %-38s %10lu bytes\n", u8(rel), a.nFileSizeLow);
	else
		out("  %-38s MISSING\n", u8(rel));
}

static void system_info(void)
{
	typedef LONG(WINAPI *rtl_get_version)(OSVERSIONINFOEXW *);
	rtl_get_version get = (rtl_get_version)(void *)GetProcAddress(
		GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
	OSVERSIONINFOEXW v;
	SYSTEM_INFO si;
	wchar_t p[MAX_PATH];
	UINT n;

	memset(&v, 0, sizeof(v));
	v.dwOSVersionInfoSize = sizeof(v);
	if (get)
		get(&v);
	GetNativeSystemInfo(&si);
	out("== System\n");
	out("  Windows %lu.%lu build %lu %s, %s\n", v.dwMajorVersion, v.dwMinorVersion,
		v.dwBuildNumber, u8(v.szCSDVersion),
		si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "64-bit" : "not x64");
	out("  Folder: %s\n", u8(g_dir));

	out("\n== Files\n");
	check_file(L"HantekWrapper.dll");
	check_file(L"HantekWrapper.h");
	check_file(L"HantekProxy.exe");
	check_file(L"HTMarch.dll");
	check_file(L"libusb\\HantekUSB.dll");
	check_file(L"libusb\\HantekUSB.h");
	check_file(L"libusb\\fx2lafw-hantek-6022bl.fw");
	check_file(L"libusb\\fx2lafw-hantek-6022be.fw");

	/* HTMarch.dll is built with Visual C++ 2010 and needs its 32-bit runtime. */
	n = GetSystemWow64DirectoryW(p, MAX_PATH);
	if (n && n < MAX_PATH - 16) {
		wchar_t local[MAX_PATH];

		wcscat(p, L"\\msvcr100.dll");
		path_of(L"msvcr100.dll", local);
		out("  Visual C++ 2010 x86 runtime (msvcr100.dll, needed by HTMarch.dll): %s\n",
			GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES ? "present in SysWOW64" :
			GetFileAttributesW(local) != INVALID_FILE_ATTRIBUTES ? "present next to HTMarch.dll" :
			"MISSING (install the Microsoft Visual C++ 2010 Redistributable x86)");
	}
}

/* Which driver Windows uses for the scope's USB IDs. Returns 1 if one is found. */
static int list_drivers(void)
{
	static const wchar_t *ids[] = {
		L"VID_04B4&PID_602A", L"VID_04B5&PID_602A", L"VID_04B4&PID_6022",
		L"VID_04B5&PID_6022", L"VID_1D50&PID_608E",
	};
	HDEVINFO h = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
	SP_DEVINFO_DATA d;
	DWORD i;
	int found = 0;
	size_t k;

	out("\n== Windows drivers for Hantek USB IDs (devices plugged in now)\n");
	if (h == INVALID_HANDLE_VALUE) {
		out("  SetupDiGetClassDevs failed (%lu)\n", GetLastError());
		return 0;
	}
	d.cbSize = sizeof(d);
	for (i = 0; SetupDiEnumDeviceInfo(h, i, &d); i++) {
		wchar_t hw[1024] = L"", up[1024], desc[256] = L"", svc[128] = L"";
		ULONG status = 0, problem = 0;

		if (!SetupDiGetDeviceRegistryPropertyW(h, &d, SPDRP_HARDWAREID, NULL,
				(PBYTE)hw, sizeof(hw) - 4, NULL))
			continue;
		wcscpy(up, hw);
		_wcsupr(up);
		for (k = 0; k < sizeof(ids) / sizeof(ids[0]); k++) {
			if (wcsstr(up, ids[k]))
				break;
		}
		if (k == sizeof(ids) / sizeof(ids[0]))
			continue;
		found = 1;
		SetupDiGetDeviceRegistryPropertyW(h, &d, SPDRP_DEVICEDESC, NULL, (PBYTE)desc,
			sizeof(desc) - 2, NULL);
		SetupDiGetDeviceRegistryPropertyW(h, &d, SPDRP_SERVICE, NULL, (PBYTE)svc,
			sizeof(svc) - 2, NULL);
		out("  \"%s\"  %s\n", u8(desc), u8(hw));
		out("    driver service: %s", svc[0] ? u8(svc) : "(none)");
		if (CM_Get_DevNode_Status(&status, &problem, d.DevInst, 0) == CR_SUCCESS) {
			if (status & DN_HAS_PROBLEM)
				out(", PROBLEM code %lu (28 = no driver installed, 10 = cannot start)", problem);
			else
				out(", %s", (status & DN_STARTED) ? "running" : "not started");
		}
		out("%s\n", _wcsicmp(svc, L"WinUSB") == 0 ? "  -> libusb path" :
			svc[0] ? "  -> SDK path (Hantek driver)" : "");
	}
	SetupDiDestroyDeviceInfoList(h);
	if (!found)
		out("  None: the scope is not plugged in, or Windows does not see it.\n");
	return found;
}

/* The Hantek driver creates \\.\d602a-0, which HTMarch.dll opens. */
static int hantek_interface(void)
{
	HANDLE h = CreateFileA("\\\\.\\d602a-0", GENERIC_WRITE, FILE_SHARE_WRITE, NULL,
		OPEN_EXISTING, 0, NULL);

	out("\n== Hantek driver interface \\\\.\\d602a-0 (what HTMarch.dll opens)\n");
	if (h == INVALID_HANDLE_VALUE) {
		out("  not available (error %lu): the Hantek driver is not loaded for a 6022BL\n",
			GetLastError());
		return 0;
	}
	CloseHandle(h);
	out("  opened OK: the Hantek driver is loaded\n");
	return 1;
}

/* ---------------------------------------------------------------- SDK path */

typedef int(__stdcall *pf_connect)(void);
typedef void(__stdcall *pf_disconnect)(void);
typedef short(__stdcall *pf_open)(unsigned short);
typedef unsigned short(__stdcall *pf_choose)(unsigned short, short);
typedef short(__stdcall *pf_timediv)(unsigned short, int);
typedef short(__stdcall *pf_read)(unsigned short, short *, short *, unsigned long, int);
typedef short(__stdcall *pf_voltdiv)(unsigned short, int, int);
typedef short(__stdcall *pf_cal)(unsigned short, short *, short);

static void print_log_tail(const wchar_t *rel, int lines)
{
	static char buf[65536];
	wchar_t p[MAX_PATH];
	FILE *f;
	long size, start;
	size_t n;
	char *s;
	int count = 0;

	path_of(rel, p);
	f = _wfopen(p, L"rb");
	if (!f) {
		out("  (%s not found)\n", u8(rel));
		return;
	}
	fseek(f, 0, SEEK_END);
	size = ftell(f);
	start = size > (long)sizeof(buf) - 1 ? size - (long)sizeof(buf) + 1 : 0;
	fseek(f, start, SEEK_SET);
	n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	for (s = buf + n; s > buf; s--) {
		if (*s == '\n' && ++count > lines) {
			s++;
			break;
		}
	}
	out("  --- last lines of %s ---\n%s\n  ---\n", u8(rel), s);
}

static void run_sdk(void)
{
	static short a[SDK_LEN], b[SDK_LEN];
	static int ia[SDK_LEN], ib[SDK_LEN];
	static const struct { int td; double rate; } tests[] = {
		{ 14, 1e6 }, { 13, 4e6 }, { 11, 16e6 }, { 0, 48e6 },
	};
	wchar_t p[MAX_PATH], cwd[MAX_PATH];
	HMODULE dll;
	pf_connect connect;
	pf_disconnect disconnect;
	pf_open open_dev;
	pf_choose choose;
	pf_timediv timediv;
	pf_read readdata;
	pf_voltdiv voltdiv;
	pf_cal getcal;
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	DWORD code;
	double t0, last_end = 0, ref_freq = 0;
	int r, i, k, t;
	struct stats s1, s2;

	out("\n== SDK path test (HantekWrapper.dll -> HantekProxy.exe -> HTMarch.dll)\n");
	path_of(L"HantekWrapper.dll", p);
	dll = LoadLibraryW(p);
	if (!dll) {
		out("  Cannot load HantekWrapper.dll (error %lu)\n", GetLastError());
		return;
	}
	connect = (pf_connect)(void *)GetProcAddress(dll, "connectToProxy");
	disconnect = (pf_disconnect)(void *)GetProcAddress(dll, "disconnectFromProxy");
	open_dev = (pf_open)(void *)GetProcAddress(dll, "dsoOpenDevice");
	choose = (pf_choose)(void *)GetProcAddress(dll, "dsoChooseDevice");
	timediv = (pf_timediv)(void *)GetProcAddress(dll, "dsoSetTimeDIV");
	readdata = (pf_read)(void *)GetProcAddress(dll, "dsoReadHardData_LA");
	voltdiv = (pf_voltdiv)(void *)GetProcAddress(dll, "dsoSetVoltDIV");
	getcal = (pf_cal)(void *)GetProcAddress(dll, "dsoGetCalLevel");
	if (!connect || !disconnect || !open_dev || !choose || !timediv || !readdata ||
			!voltdiv || !getcal) {
		out("  HantekWrapper.dll lacks functions of this version (old DLL?)\n");
		FreeLibrary(dll);
		return;
	}

	/* Start the proxy like MATLAB does: no window, log in this folder. */
	path_of(L"HantekProxy.exe", p);
	wcscpy(cwd, g_dir);
	memset(&si, 0, sizeof(si));
	si.cb = sizeof(si);
	memset(&pi, 0, sizeof(pi));
	if (!CreateProcessW(p, NULL, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, cwd, &si, &pi)) {
		out("  Cannot start HantekProxy.exe (error %lu)\n", GetLastError());
		FreeLibrary(dll);
		return;
	}
	Sleep(1000);
	if (GetExitCodeProcess(pi.hProcess, &code) && code != STILL_ACTIVE) {
		if (code == 2) {
			/* No point in connecting: the proxy could not load HTMarch.dll. */
			out("  HantekProxy.exe could not load HTMarch.dll (exit code 2): see the log below.\n"
				"  Most often the Microsoft Visual C++ 2010 Redistributable (x86) is not installed.\n");
			goto done;
		}
		out("  HantekProxy.exe exited with code %lu (1 = another HantekProxy.exe is already "
			"running, which this test then uses)\n", code);
	}

	t0 = now_s();
	r = connect();
	out("  connectToProxy      -> %d (%.2f s)%s\n", r, now_s() - t0, r == 1 ? "" : "  FAILED");
	if (r != 1)
		goto done;
	r = open_dev(0);
	out("  dsoOpenDevice(0)    -> %d%s\n", r, r == 1 ? "" :
		"  FAILED: scope not found by the Hantek driver");
	if (r != 1)
		goto done;
	r = choose(0, 1);
	out("  dsoChooseDevice(0,1)-> %d\n", r);
	Sleep(800);

	r = getcal(0, g_cal, 32);
	out("  dsoGetCalLevel(32)  -> %d\n", r);
	if (r == 1) {
		FILE *f;

		g_cal_ok = 1;
		out("    zero levels, nVoltDIV 0..7 (CH1,CH2 pairs), rates <= 16 MSa/s:");
		for (i = 0; i < 16; i++)
			out(" %d", g_cal[i]);
		out("\n    zero levels, nVoltDIV 0..7 (CH1,CH2 pairs), 48 MSa/s:       ");
		for (i = 16; i < 32; i++)
			out(" %d", g_cal[i]);
		out("\n");
		path_of(L"hantek_cal.txt", p);
		f = _wfopen(p, L"w");
		if (f) {
			for (i = 0; i < 32; i++)
				fprintf(f, "%d ", g_cal[i]);
			fprintf(f, "\n");
			fclose(f);
		}
	}
	r = voltdiv(0, 0, 5);
	k = voltdiv(0, 1, 5);
	out("  dsoSetVoltDIV(CH1/CH2, 5 = 1 V/div, gain 1) -> %d / %d\n", r, k);

	for (t = 0; t < (int)(sizeof(tests) / sizeof(tests[0])); t++) {
		r = timediv(0, tests[t].td);
		out("  dsoSetTimeDIV(%d) -> %d   [expected %.0f Sa/s]\n", tests[t].td, r, tests[t].rate);
		for (k = 0; k < 2; k++) {
			double start = now_s(), dt;

			r = readdata(0, a, b, SDK_LEN, 0);
			dt = now_s() - start;
			out("    capture %d: dsoReadHardData_LA(%d samples) -> %d in %.3f s", k + 1,
				SDK_LEN, r, dt);
			if (last_end > 0)
				out(", %.0f ms after the previous call returned", 1e3 * (start - last_end));
			out("\n");
			last_end = now_s();
			if (r != 1)
				continue;
			for (i = 0; i < SDK_LEN; i++) {
				ia[i] = a[i];
				ib[i] = b[i];
			}
			analyze(ia, SDK_LEN, tests[t].rate, &s1);
			analyze(ib, SDK_LEN, tests[t].rate, &s2);
			print_channel("CH1", &s1, cal_zero(0, tests[t].td <= 10), 1);
			print_channel("CH2", &s2, cal_zero(1, tests[t].td <= 10), 1);
			/* The same periodic signal must look equally fast at every rate. */
			if (s1.freq > 0 && ref_freq == 0)
				ref_freq = s1.freq;
			else if (s1.freq > 0 && (s1.freq > 1.1 * ref_freq || s1.freq < 0.9 * ref_freq))
				out("      !! CH1 frequency is %.2f times the value at the first rate: samples are "
					"being lost at this rate, its time axis is wrong\n", s1.freq / ref_freq);
			if (t == 0 && k == 0) {
				print_excerpt(ia, ib);
				write_csv(L"hantek_sdk_capture.csv", ia, ib, SDK_LEN);
			}
		}
	}

done:
	disconnect();
	if (GetExitCodeProcess(pi.hProcess, &code) && code == STILL_ACTIVE)
		TerminateProcess(pi.hProcess, 0);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	FreeLibrary(dll);
	print_log_tail(L"HantekProxy.log", 20);
}

/* ------------------------------------------------------------- libusb path */

typedef int (*pf_i_v)(void);
typedef void (*pf_v_v)(void);
typedef int (*pf_i_i)(int);
typedef int (*pf_i_ii)(int, int);
typedef int (*pf_i_d)(double);
typedef int (*pf_i_s)(const char *);
typedef int (*pf_list)(char *, int);
typedef int (*pf_block)(unsigned char *, unsigned char *, int);
typedef int (*pf_get)(unsigned char *, unsigned char *, int, double *);
typedef int (*pf_status)(double *);
typedef const char *(*pf_err)(void);

static HMODULE g_hu;

static HMODULE load_hantekusb(void)
{
	wchar_t p[MAX_PATH];

	if (g_hu)
		return g_hu;
	path_of(L"libusb\\HantekUSB.dll", p);
	g_hu = LoadLibraryW(p);
	if (!g_hu) {
		path_of(L"HantekUSB.dll", p);
		g_hu = LoadLibraryW(p);
	}
	return g_hu;
}


/* Lists USB devices through HantekUSB; returns 1 if libusb can open a Hantek scope. */
static int list_usb(void)
{
	static char text[16384];
	pf_list huListDevices;
	pf_err huLastError;
	int n;

	out("\n== USB devices seen by libusb (libusb\\HantekUSB.dll)\n");
	if (!load_hantekusb()) {
		out("  Cannot load libusb\\HantekUSB.dll (error %lu)\n", GetLastError());
		return 0;
	}
	huListDevices = (pf_list)(void *)GetProcAddress(g_hu, "huListDevices");
	huLastError = (pf_err)(void *)GetProcAddress(g_hu, "huLastError");
	if (!huListDevices) {
		out("  HantekUSB.dll is an older version without huListDevices\n");
		return 0;
	}
	n = huListDevices(text, sizeof(text));
	if (n < 0) {
		out("  huListDevices failed: %s\n", huLastError());
		return 0;
	}
	out("  %d device(s)\n", n);
	{
		char *line = text, *nl;

		while (*line) {
			nl = strchr(line, '\n');
			if (nl)
				*nl = 0;
			out("  %s\n", line);
			if (!nl)
				break;
			line = nl + 1;
		}
	}
	return strstr(text, "WinUSB driver OK") != NULL;
}

static void run_libusb(int simulate)
{
	static unsigned char a8[BLOCK_LEN > CHUNK ? BLOCK_LEN : CHUNK], b8[BLOCK_LEN > CHUNK ? BLOCK_LEN : CHUNK];
	static int ia[BLOCK_LEN > CHUNK ? BLOCK_LEN : CHUNK], ib[BLOCK_LEN > CHUNK ? BLOCK_LEN : CHUNK];
	static const double rates[] = { 1e6, 4e6, 8e6, 16e6 };
	pf_i_i huCheckFirmware;
	pf_i_i huSetSimulation;
	pf_i_v huOpen;
	pf_v_v huClose;
	pf_i_d huSetSampleRate;
	pf_i_ii huSetGain;
	pf_block huReadBlock;
	pf_i_i startStreaming;
	pf_i_v stopStreaming;
	pf_get getStreamData;
	pf_status getQueueStatus;
	pf_err huLastError;
	double st[12], t0, first, next;
	int r, i, n, t, jumps, last_n;
	struct stats s1, s2;

	out("\n== libusb path test (libusb\\HantekUSB.dll + sigrok fx2lafw firmware)%s\n",
		simulate ? " - SIMULATED DATA" : "");
	if (!load_hantekusb()) {
		out("  Cannot load libusb\\HantekUSB.dll (error %lu)\n", GetLastError());
		return;
	}
	huCheckFirmware = (pf_i_i)(void *)GetProcAddress(g_hu, "huCheckFirmware");
	huSetSimulation = (pf_i_i)(void *)GetProcAddress(g_hu, "huSetSimulation");
	huOpen = (pf_i_v)(void *)GetProcAddress(g_hu, "huOpen");
	huClose = (pf_v_v)(void *)GetProcAddress(g_hu, "huClose");
	huSetSampleRate = (pf_i_d)(void *)GetProcAddress(g_hu, "huSetSampleRate");
	huSetGain = (pf_i_ii)(void *)GetProcAddress(g_hu, "huSetGain");
	huReadBlock = (pf_block)(void *)GetProcAddress(g_hu, "huReadBlock");
	startStreaming = (pf_i_i)(void *)GetProcAddress(g_hu, "startStreaming");
	stopStreaming = (pf_i_v)(void *)GetProcAddress(g_hu, "stopStreaming");
	getStreamData = (pf_get)(void *)GetProcAddress(g_hu, "getStreamData");
	getQueueStatus = (pf_status)(void *)GetProcAddress(g_hu, "getQueueStatus");
	huLastError = (pf_err)(void *)GetProcAddress(g_hu, "huLastError");

	r = huCheckFirmware(1);
	out("  firmware fx2lafw-hantek-6022bl.fw: %s\n", r > 0 ? "found" : huLastError());
	huSetSimulation(simulate ? 1 : 0);
	t0 = now_s();
	r = huOpen();
	out("  huOpen -> %d (%.2f s, includes firmware upload and USB re-enumeration)\n",
		r, now_s() - t0);
	if (r < 0) {
		out("  ERROR: %s\n", huLastError());
		/* What is on the bus now, e.g. 1D50:608E without a driver */
		list_drivers();
		list_usb();
		return;
	}
	huSetGain(0, 1);
	huSetGain(1, 1);

	/* One block at 1 MSa/s */
	huSetSampleRate(1e6);
	t0 = now_s();
	r = huReadBlock(a8, b8, BLOCK_LEN);
	out("  huReadBlock(%d samples at 1 MSa/s) -> %d in %.2f s\n", BLOCK_LEN, r, now_s() - t0);
	if (r == BLOCK_LEN) {
		getQueueStatus(st);
		out("    measured %.0f Sa/s over %.2f s, USB transfer %.0f bytes\n", st[8], st[6], st[11]);
		for (i = 0; i < BLOCK_LEN; i++) {
			ia[i] = a8[i];
			ib[i] = b8[i];
		}
		analyze(ia, BLOCK_LEN, 1e6, &s1);
		analyze(ib, BLOCK_LEN, 1e6, &s2);
		print_channel("CH1", &s1, cal_zero(0, 0), 1);
		print_channel("CH2", &s2, cal_zero(1, 0), 1);
		print_excerpt(ia, ib);
		write_csv(L"hantek_libusb_capture.csv", ia, ib, SDK_LEN);
	} else {
		out("  ERROR: %s\n", huLastError());
	}

	/* Continuous streaming at increasing rates */
	for (t = 0; t < (int)(sizeof(rates) / sizeof(rates[0])); t++) {
		huSetSampleRate(rates[t]);
		r = startStreaming((int)(2 * rates[t])); /* 2 s buffer: read every 20 ms */
		if (r < 0) {
			out("  startStreaming at %.0f Sa/s -> %d: %s\n", rates[t], r, huLastError());
			continue;
		}
		next = 0;
		jumps = 0;
		last_n = 0;
		n = 0;
		t0 = now_s();
		while (now_s() - t0 < STREAM_SECONDS) {
			Sleep(20);
			while ((n = getStreamData(a8, b8, CHUNK, &first)) > 0) {
				if (first != next)
					jumps++;
				next = first + n;
				last_n = n;
			}
			if (n < 0)
				break;
		}
		if (n < 0)
			out("  getStreamData -> %d: %s\n", n, huLastError());
		stopStreaming();
		while ((n = getStreamData(a8, b8, CHUNK, &first)) > 0) {
			if (first != next)
				jumps++;
			next = first + n;
			last_n = n;
		}
		getQueueStatus(st);
		out("  stream %5.1f MSa/s: %.0f samples in %.2f s, measured %.0f Sa/s = %.1f%%%s, "
			"dropped %.0f in %.0f gap(s), index jumps %d, transfer %.0f bytes%s\n",
			rates[t] / 1e6, st[3], st[6], st[8], st[7] > 0 ? 100 * st[8] / st[7] : 0,
			st[6] > 1 && st[8] < 0.99 * st[7] ? " (USB LOST DATA)" : "",
			st[4], st[5], jumps, st[11], st[0] < 0 ? "  STREAM ERROR" : "");
		if (st[0] < 0)
			out("    %s\n", huLastError());
		if (last_n > 0) {
			for (i = 0; i < last_n; i++) {
				ia[i] = a8[i];
				ib[i] = b8[i];
			}
			analyze(ia, last_n, rates[t], &s1);
			analyze(ib, last_n, rates[t], &s2);
			print_channel("CH1", &s1, cal_zero(0, rates[t] > 16e6), 1);
			print_channel("CH2", &s2, cal_zero(1, rates[t] > 16e6), 1);
		}
	}
	huClose();
}

/* ------------------------------------------------------------------- main */

static void load_cal_file(void)
{
	wchar_t p[MAX_PATH];
	FILE *f;
	int i, v;

	path_of(L"hantek_cal.txt", p);
	f = _wfopen(p, L"r");
	if (!f)
		return;
	for (i = 0; i < 32 && fscanf(f, "%d", &v) == 1; i++)
		g_cal[i] = (short)v;
	fclose(f);
	g_cal_ok = i == 32;
}

int main(int argc, char **argv)
{
	int opt_sdk = 0, opt_libusb = 0, opt_sim = 0, opt_pause = 1, i, hantek_drv, winusb;
	wchar_t p[MAX_PATH], name[64];
	char when[64];
	time_t now = time(NULL);
	struct tm *lt = localtime(&now);
	wchar_t *slash;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--sdk")) opt_sdk = 1;
		else if (!strcmp(argv[i], "--libusb")) opt_libusb = 1;
		else if (!strcmp(argv[i], "--simulate")) opt_sim = 1;
		else if (!strcmp(argv[i], "--no-pause")) opt_pause = 0;
		else {
			printf("Usage: hantek_diag.exe [--sdk] [--libusb] [--simulate] [--no-pause]\n");
			return 2;
		}
	}

	GetModuleFileNameW(NULL, g_dir, MAX_PATH);
	slash = wcsrchr(g_dir, L'\\');
	if (slash)
		*slash = 0;
	wcsftime(name, 64, L"hantek_report_%Y%m%d_%H%M%S.txt", lt);
	path_of(name, p);
	g_report = _wfopen(p, L"w");
	strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", lt);

	out("Hantek 6022 diagnostic report (hantek_diag %s), %s\n", DIAG_VERSION, when);
	out("Options:%s%s%s\n\n", opt_sdk ? " --sdk" : "", opt_libusb ? " --libusb" : "",
		opt_sim ? " --simulate" : "");
	system_info();
	list_drivers();
	hantek_drv = hantek_interface();
	winusb = list_usb();
	load_cal_file();

	if (opt_sdk || (hantek_drv && !opt_libusb && !opt_sim))
		run_sdk();
	if (opt_libusb || opt_sim || (winusb && !opt_sdk))
		run_libusb(opt_sim);
	if (!opt_sdk && !opt_libusb && !opt_sim && !hantek_drv && !winusb)
		out("\n== Nothing to test\n  Neither the Hantek driver (SDK path) nor WinUSB (libusb path) "
			"is active for the scope. Plug it in; see TESTING.md.\n");

	out("\n== End of report\n");
	if (g_report) {
		fclose(g_report);
		printf("\nReport saved to %s\n", u8(p));
	}
	if (opt_pause) {
		printf("Press Enter to close.\n");
		getchar();
	}
	return 0;
}
