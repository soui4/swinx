#include <fileapi.h>
#include <sys/stat.h>
#include <assert.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <dirent.h>
#include <sys/types.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <libgen.h>

#include "handle.h"
#include "tostring.h"
#include "debug.h"
#define kLogTag "file"

struct _FileData
{
    int fd;
    _FileData()
        : fd(-1)
    {
    }
    virtual ~_FileData()
    {
        if (fd != -1)
        {
            close(fd);
        }
    }
};

void FreeFileData(void *ptr)
{
    delete (_FileData *)ptr;
}

HANDLE
WINAPI
CreateFileA(LPCSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode, LPSECURITY_ATTRIBUTES lpSecurityAttributes __attribute__((unused)), DWORD dwCreationDisposition, DWORD dwFlagsAndAttributes __attribute__((unused)), HANDLE hTemplateFile __attribute__((unused)))
{
    _FileData *fd = new _FileData;
    int mode = O_RDONLY;
    DWORD dwAccess = 0;
    if (dwDesiredAccess & GENERIC_READ)
        dwAccess |= FILE_GENERIC_READ;
    if (dwDesiredAccess & GENERIC_WRITE)
        dwAccess |= FILE_GENERIC_WRITE;
    if (dwDesiredAccess & GENERIC_EXECUTE)
        dwAccess |= FILE_GENERIC_EXECUTE;
    if (dwDesiredAccess & GENERIC_ALL)
        dwAccess |= FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE;

    if ((dwAccess & (FILE_READ_DATA | FILE_WRITE_DATA)) == (FILE_READ_DATA | FILE_WRITE_DATA))
        mode = O_RDWR;
    else if (dwAccess & FILE_WRITE_DATA)
        mode = O_WRONLY;
    if (!(dwShareMode & (FILE_SHARE_READ | FILE_SHARE_DELETE | FILE_SHARE_WRITE)))
        mode |= O_EXCL;
    if (dwCreationDisposition == CREATE_NEW)
    {
        mode |= O_CREAT;
    }
    else if (dwCreationDisposition == CREATE_ALWAYS)
    {
        struct stat st;
        if (-1 == stat(lpFileName, &st))
        {
            mode |= O_CREAT;
        }
    }
    else if (dwCreationDisposition == OPEN_ALWAYS)
    {
        // open existing or create if missing
        mode |= O_CREAT;
    }
    else if (dwCreationDisposition == TRUNCATE_EXISTING)
        mode |= O_TRUNC;
    fd->fd = open(lpFileName, mode, 0644);
    if (fd->fd == -1)
    {
        delete fd;
        return INVALID_HANDLE_VALUE;
    }
    return InitHandle(FILE_OBJ, fd, FreeFileData);
}

HANDLE WINAPI CreateFileW(LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode, LPSECURITY_ATTRIBUTES lpSecurityAttributes, DWORD dwCreationDisposition, DWORD dwFlagsAndAttributes, HANDLE hTemplateFile)
{
    char szPath[MAX_PATH];
    if (0 == WideCharToMultiByte(CP_UTF8, 0, lpFileName, -1, szPath, MAX_PATH, nullptr, nullptr))
        return INVALID_HANDLE_VALUE;
    return CreateFileA(szPath, dwDesiredAccess, dwShareMode, lpSecurityAttributes, dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

static _FileData *GetFD(HANDLE h)
{
    if (h == INVALID_HANDLE_VALUE)
        return nullptr;
    _Handle *handle = AsHandle(h);
    if (handle->type == FILE_OBJ)
        return (_FileData *)handle->ptr;
    return nullptr;
}

BOOL WINAPI GetFileSizeEx(HANDLE hFile, PLARGE_INTEGER lpFileSize)
{
    _FileData *fd = GetFD(hFile);
    if (!fd)
        return FALSE;
    off_t pos = lseek(fd->fd, 0, SEEK_CUR);
    lpFileSize->QuadPart = lseek(fd->fd, 0, SEEK_END);
    lseek(fd->fd, pos, SEEK_SET);
    return TRUE;
}

DWORD WINAPI GetFileSize(HANDLE hFile, LPDWORD lpFileSizeHigh)
{
    LARGE_INTEGER sz;
    sz.QuadPart = 0;
    if (GetFileSizeEx(hFile, &sz))
    {
        if (lpFileSizeHigh)
            *lpFileSizeHigh = sz.HighPart;
        return sz.LowPart;
    }
    return 0;
}

// Windows FILETIME: 100ns ticks since 1601-01-01 UTC.
// Unix timespec: seconds + nanoseconds since 1970-01-01 UTC.
// The epoch offset between the two is 11644473600 seconds.
static const uint64_t kFileTimeEpochOffsetSecs = 11644473600ULL;
static const uint64_t kTicksPerSecond = 10000000ULL;

static void FileTime2TimeSpec(const LPFILETIME fts, struct timespec &ts)
{
    if (!fts)
        return;
    uint64_t ticks;
    memcpy(&ticks, fts, sizeof(uint64_t));
    uint64_t secs = ticks / kTicksPerSecond;
    if (secs < kFileTimeEpochOffsetSecs)
    {
        // predates the Unix epoch; clamp to epoch (timespec can't represent
        // it portably here)
        ts.tv_sec = 0;
        ts.tv_nsec = 0;
        return;
    }
    ts.tv_sec = (time_t)(secs - kFileTimeEpochOffsetSecs);
    ts.tv_nsec = (long)((ticks % kTicksPerSecond) * 100);
}

static void TimeSpec2FileTime(const struct timespec &ts, LPFILETIME fts)
{
    if (!fts)
        return;
    if (ts.tv_sec < 0)
    {
        uint64_t zero = 0;
        memcpy(fts, &zero, sizeof(uint64_t));
        return;
    }
    uint64_t ticks = (uint64_t)ts.tv_sec * kTicksPerSecond + kFileTimeEpochOffsetSecs * kTicksPerSecond + (uint64_t)ts.tv_nsec / 100;
    memcpy(fts, &ticks, sizeof(uint64_t));
}

BOOL WINAPI SetFileTime(HANDLE hFile, const LPFILETIME lpCreationTime __attribute__((unused)), const LPFILETIME lpLastAccessTime, const LPFILETIME lpLastWriteTime)
{
    _FileData *fd = GetFD(hFile);
    if (!fd)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    // Win32 semantics: a NULL time keeps the current value, which maps to
    // UTIME_OMIT. Uninitialized entries would feed garbage nanoseconds into
    // futimens and make the call fail with EINVAL.
    struct timespec ts[2] = { { 0, UTIME_OMIT }, { 0, UTIME_OMIT } };
    if (lpLastAccessTime)
    {
        FileTime2TimeSpec(lpLastAccessTime, ts[0]);
    }
    if (lpLastWriteTime)
    {
        FileTime2TimeSpec(lpLastWriteTime, ts[1]);
    }

    if (0 == futimens(fd->fd, ts))
        return TRUE;

    /* 与 Win32 一致：失败必须留下可查询的错误码。POSIX 侧 GetLastError()
     * 返回 errno，futimens 失败时通常已填好；兜底一个 EINVAL 防止空码。 */
    SetLastError(errno != 0 ? errno : EINVAL);
    return FALSE;
}

BOOL WINAPI GetFileTime(HANDLE hFile, LPFILETIME lpCreationTime, LPFILETIME lpLastAccessTime, LPFILETIME lpLastWriteTime)
{
    if (_FileData *fd = GetFD(hFile))
    {
        struct stat st;
        if (0 != fstat(fd->fd, &st))
            return FALSE;
#ifdef __APPLE__
        TimeSpec2FileTime(st.st_atimespec, lpLastAccessTime);
        TimeSpec2FileTime(st.st_mtimespec, lpLastWriteTime);
        TimeSpec2FileTime(st.st_ctimespec, lpCreationTime);
#else
        TimeSpec2FileTime(st.st_ctim, lpCreationTime);
        TimeSpec2FileTime(st.st_mtim, lpLastWriteTime);
        TimeSpec2FileTime(st.st_atim, lpLastAccessTime);
#endif
        return TRUE;
    }
    else
    {
        return FALSE;
    }
}

BOOL ReadFile(HANDLE hFile, LPVOID lpBuffer, DWORD nNumberOfBytesToRead, LPDWORD lpNumberOfBytesRead, LPOVERLAPPED lpOverlapped __attribute__((unused)))
{
    if (_FileData *fd = GetFD(hFile))
    {
        if (fd->fd == -1)
            return FALSE;
        // a short read is not an error (Win32 returns TRUE with the actual
        // byte count; FALSE only on error / broken pipe)
        int readed = read(fd->fd, lpBuffer, nNumberOfBytesToRead);
        if (readed < 0)
        {
            if (lpNumberOfBytesRead)
                *lpNumberOfBytesRead = 0;
            return FALSE;
        }
        if (lpNumberOfBytesRead)
            *lpNumberOfBytesRead = readed;
        return TRUE;
    }
    return FALSE;
}

BOOL WINAPI WriteFile(HANDLE hFile, LPCVOID lpBuffer, DWORD nNumberOfBytesToWrite, LPDWORD lpNumberOfBytesWritten, LPOVERLAPPED lpOverlapped __attribute__((unused)))
{
    if (_FileData *fd = GetFD(hFile))
    {
        if (fd->fd == -1)
            return FALSE;
        int writed = write(fd->fd, lpBuffer, nNumberOfBytesToWrite);
        if (lpNumberOfBytesWritten)
            *lpNumberOfBytesWritten = writed;
        return (DWORD)writed == nNumberOfBytesToWrite;
    }
    return FALSE;
}

int _open_osfhandle(HANDLE hFile, int flags __attribute__((unused)))
{
    _FileData *fd = GetFD(hFile);
    if (!fd)
        return -1;
    return fd->fd;
}

/* extend a file beyond the current end of file */
static bool grow_file(int unix_fd, uint64_t new_size)
{
    static const char zero = 0;
    off_t size = new_size;

    if (sizeof(new_size) > sizeof(size) && size != new_size)
    {
        set_error(STATUS_INVALID_PARAMETER);
        return false;
    }
    /* extend the file one byte beyond the requested size and then truncate it */
    /* this should work around ftruncate implementations that can't extend files */
    if (pwrite(unix_fd, &zero, 1, size) != -1)
    {
        return ftruncate(unix_fd, size) == 0;
    }
    return false;
}

static bool set_fd_eof(int fd, uint64_t eof)
{
    struct stat st;

    if (fd == -1)
    {
        return false;
    }
    if (fstat(fd, &st) == -1)
    {
        return false;
    }
    if (eof < (uint64_t)st.st_size)
    {
        return -1 != ftruncate(fd, eof);
    }
    else
    {
        return grow_file(fd, eof);
    }
}

/***********************************************************************
 *	SetFilePointer   (kernelbase.@)
 */
DWORD WINAPI SetFilePointer(HANDLE file, LONG distance, LONG *highword, DWORD method)
{
    LARGE_INTEGER dist, pos;
    dist.QuadPart = (LONGLONG)distance;
    if (!SetFilePointerEx(file, dist, &pos, method))
        return 0;
    if (highword)
        *highword = pos.HighPart;
    return pos.LowPart;
}

BOOL WINAPI SetFilePointerEx(HANDLE hFile, LARGE_INTEGER dist, PLARGE_INTEGER lpNewFilePointer, DWORD method)
{
    _FileData *fd = GetFD(hFile);
    if (!fd)
    {
        return FALSE;
    }
    LARGE_INTEGER newpos = dist;
    switch (method)
    {
    case FILE_BEGIN:
        newpos.QuadPart = dist.QuadPart;
        break;
    case FILE_CURRENT:
        newpos.QuadPart = dist.QuadPart + lseek(fd->fd, 0, SEEK_CUR);
        break;
    case FILE_END:
    {
        struct stat st = {};
        if (fstat(fd->fd, &st) == -1)
        {
            SetLastError(INVALID_SET_FILE_POINTER);
            return FALSE;
        }
        newpos.QuadPart = dist.QuadPart + st.st_size;
        break;
    }
    }
    if (newpos.QuadPart < 0)
    {
        SetLastError(ERROR_NEGATIVE_SEEK);
        return FALSE;
    }

    off_t nowPos = lseek(fd->fd, newpos.QuadPart, SEEK_SET);
    if (nowPos == (off_t)-1)
    {
        SetLastError(INVALID_SET_FILE_POINTER);
        return FALSE;
    }
    if (lpNewFilePointer)
    {
        lpNewFilePointer->QuadPart = nowPos;
    }
    return TRUE;
}

/**************************************************************************
 *	SetEndOfFile   (kernelbase.@)
 */
BOOL WINAPI SetEndOfFile(HANDLE file)
{
    _FileData *fd = GetFD(file);
    if (!fd)
    {
        return 0;
    }
    LARGE_INTEGER pos;
    pos.QuadPart = lseek(fd->fd, 0, SEEK_CUR);
    return set_fd_eof(fd->fd, pos.QuadPart);
}

typedef short CSHORT;
typedef struct _TIME_FIELDS
{
    CSHORT Year;
    CSHORT Month;
    CSHORT Day;
    CSHORT Hour;
    CSHORT Minute;
    CSHORT Second;
    CSHORT Milliseconds;
    CSHORT Weekday;
} TIME_FIELDS, *PTIME_FIELDS;

#define TICKSPERSEC              10000000
#define TICKSPERMSEC             10000
#define SECSPERDAY               86400
#define SECSPERHOUR              3600
#define SECSPERMIN               60
#define MINSPERHOUR              60
#define HOURSPERDAY              24
#define EPOCHWEEKDAY             1 /* Jan 1, 1601 was Monday */
#define DAYSPERWEEK              7
#define MONSPERYEAR              12
#define DAYSPERQUADRICENTENNIUM  (365 * 400 + 97)
#define DAYSPERNORMALQUADRENNIUM (365 * 4 + 1)

/* 1601 to 1970 is 369 years plus 89 leap days */
#define SECS_1601_TO_1970  ((369 * 365 + 89) * (ULONGLONG)SECSPERDAY)
#define TICKS_1601_TO_1970 (SECS_1601_TO_1970 * TICKSPERSEC)
/* 1601 to 1980 is 379 years plus 91 leap days */
#define SECS_1601_TO_1980  ((379 * 365 + 91) * (ULONGLONG)SECSPERDAY)
#define TICKS_1601_TO_1980 (SECS_1601_TO_1980 * TICKSPERSEC)

static const int MonthLengths[2][MONSPERYEAR] = { { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }, { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 } };

static inline BOOL IsLeapYear(int Year)
{
    return Year % 4 == 0 && (Year % 100 != 0 || Year % 400 == 0);
}

/******************************************************************************
 *       RtlTimeToTimeFields [NTDLL.@]
 *
 * Convert a time into a TIME_FIELDS structure.
 *
 * PARAMS
 *   liTime     [I] Time to convert.
 *   TimeFields [O] Destination for the converted time.
 *
 * RETURNS
 *   Nothing.
 */
VOID WINAPI RtlTimeToTimeFields(const LARGE_INTEGER *liTime, PTIME_FIELDS TimeFields)
{
    int SecondsInDay;
    long int cleaps, years, yearday, months;
    long int Days;
    LONGLONG Time;

    /* Extract millisecond from time and convert time into seconds */
    TimeFields->Milliseconds = (CSHORT)((liTime->QuadPart % TICKSPERSEC) / TICKSPERMSEC);
    Time = liTime->QuadPart / TICKSPERSEC;

    /* The native version of RtlTimeToTimeFields does not take leap seconds
     * into account */

    /* Split the time into days and seconds within the day */
    Days = Time / SECSPERDAY;
    SecondsInDay = Time % SECSPERDAY;

    /* compute time of day */
    TimeFields->Hour = (CSHORT)(SecondsInDay / SECSPERHOUR);
    SecondsInDay = SecondsInDay % SECSPERHOUR;
    TimeFields->Minute = (CSHORT)(SecondsInDay / SECSPERMIN);
    TimeFields->Second = (CSHORT)(SecondsInDay % SECSPERMIN);

    /* compute day of week */
    TimeFields->Weekday = (CSHORT)((EPOCHWEEKDAY + Days) % DAYSPERWEEK);

    /* compute year, month and day of month. */
    cleaps = (3 * ((4 * Days + 1227) / DAYSPERQUADRICENTENNIUM) + 3) / 4;
    Days += 28188 + cleaps;
    years = (20 * Days - 2442) / (5 * DAYSPERNORMALQUADRENNIUM);
    yearday = Days - (years * DAYSPERNORMALQUADRENNIUM) / 4;
    months = (64 * yearday) / 1959;
    /* the result is based on a year starting on March.
     * To convert take 12 from Januari and Februari and
     * increase the year by one. */
    if (months < 14)
    {
        TimeFields->Month = months - 1;
        TimeFields->Year = years + 1524;
    }
    else
    {
        TimeFields->Month = months - 13;
        TimeFields->Year = years + 1525;
    }
    /* calculation of day of month is based on the wonderful
     * sequence of INT( n * 30.6): it reproduces the
     * 31-30-31-30-31-31 month lengths exactly for small n's */
    TimeFields->Day = yearday - (1959 * months) / 64;
    return;
}

/******************************************************************************
 *       RtlTimeFieldsToTime [NTDLL.@]
 *
 * Convert a TIME_FIELDS structure into a time.
 *
 * PARAMS
 *   ftTimeFields [I] TIME_FIELDS structure to convert.
 *   Time         [O] Destination for the converted time.
 *
 * RETURNS
 *   Success: TRUE.
 *   Failure: FALSE.
 */
BOOL WINAPI RtlTimeFieldsToTime(PTIME_FIELDS tfTimeFields, PLARGE_INTEGER Time)
{
    int month, year, cleaps, day;

    /* FIXME: normalize the TIME_FIELDS structure here */
    /* No, native just returns 0 (error) if the fields are not */
    if (tfTimeFields->Milliseconds < 0 || tfTimeFields->Milliseconds > 999 || tfTimeFields->Second < 0 || tfTimeFields->Second > 59 || tfTimeFields->Minute < 0 || tfTimeFields->Minute > 59 || tfTimeFields->Hour < 0 || tfTimeFields->Hour > 23 || tfTimeFields->Month < 1 || tfTimeFields->Month > 12 || tfTimeFields->Day < 1 || tfTimeFields->Day > MonthLengths[tfTimeFields->Month == 2 || IsLeapYear(tfTimeFields->Year)][tfTimeFields->Month - 1] || tfTimeFields->Year < 1601)
        return FALSE;

    /* now calculate a day count from the date
     * First start counting years from March. This way the leap days
     * are added at the end of the year, not somewhere in the middle.
     * Formula's become so much less complicate that way.
     * To convert: add 12 to the month numbers of Jan and Feb, and
     * take 1 from the year */
    if (tfTimeFields->Month < 3)
    {
        month = tfTimeFields->Month + 13;
        year = tfTimeFields->Year - 1;
    }
    else
    {
        month = tfTimeFields->Month + 1;
        year = tfTimeFields->Year;
    }
    cleaps = (3 * (year / 100) + 3) / 4;  /* nr of "century leap years"*/
    day = (36525 * year) / 100 - cleaps + /* year * dayperyr, corrected */
        (1959 * month) / 64 +             /* months * daypermonth */
        tfTimeFields->Day -               /* day of the month */
        584817;                           /* zero that on 1601-01-01 */
                                          /* done */

    Time->QuadPart = (((((LONGLONG)day * HOURSPERDAY + tfTimeFields->Hour) * MINSPERHOUR + tfTimeFields->Minute) * SECSPERMIN + tfTimeFields->Second) * 1000 + tfTimeFields->Milliseconds) * TICKSPERMSEC;

    return TRUE;
}

/***********************************************************************
 *           DosDateTimeToFileTime   (KERNEL32.@)
 */
BOOL WINAPI DosDateTimeToFileTime(WORD fatdate, WORD fattime, FILETIME *ft)
{
    TIME_FIELDS fields;
    LARGE_INTEGER time;

    fields.Year = (fatdate >> 9) + 1980;
    fields.Month = ((fatdate >> 5) & 0x0f);
    fields.Day = (fatdate & 0x1f);
    fields.Hour = (fattime >> 11);
    fields.Minute = (fattime >> 5) & 0x3f;
    fields.Second = (fattime & 0x1f) * 2;
    fields.Milliseconds = 0;
    if (!RtlTimeFieldsToTime(&fields, &time))
        return FALSE;
    ft->dwLowDateTime = time.u.LowPart;
    ft->dwHighDateTime = time.u.HighPart;
    return TRUE;
}

/***********************************************************************
 *           FileTimeToDosDateTime   (KERNEL32.@)
 */
BOOL WINAPI FileTimeToDosDateTime(const FILETIME *ft, WORD *fatdate, WORD *fattime)
{
    TIME_FIELDS fields;
    LARGE_INTEGER time;

    if (!fatdate || !fattime)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    time.u.LowPart = ft->dwLowDateTime;
    time.u.HighPart = ft->dwHighDateTime;
    RtlTimeToTimeFields(&time, &fields);
    if (fields.Year < 1980)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    *fattime = (fields.Hour << 11) + (fields.Minute << 5) + (fields.Second / 2);
    *fatdate = ((fields.Year - 1980) << 9) + (fields.Month << 5) + fields.Day;
    return TRUE;
}

DWORD GetFileAttributesA(LPCSTR lpFileName)
{
    if (!lpFileName)
        return INVALID_FILE_ATTRIBUTES;
    struct stat st;
    if (0 != stat(lpFileName, &st))
        return INVALID_FILE_ATTRIBUTES;
    DWORD ret = 0;
    if (S_ISDIR(st.st_mode))
        ret |= FILE_ATTRIBUTE_DIRECTORY;
    else if (!(st.st_mode & S_IWUSR))
        ret |= FILE_ATTRIBUTE_READONLY;
    else
    {
        ret |= FILE_ATTRIBUTE_NORMAL;
    }
    // hidden files on POSIX are those whose base name starts with a dot
    const char *base = strrchr(lpFileName, '/');
    if (base != nullptr)
        base++;
    else
        base = lpFileName;
    if (base[0] == '.')
    {
        ret |= FILE_ATTRIBUTE_HIDDEN;
    }
    return ret;
}

DWORD GetFileAttributesW(LPCWSTR lpFileName)
{
    std::string str;
    tostring(lpFileName, -1, str);
    return GetFileAttributesA(str.c_str());
}

BOOL WINAPI SetFileAttributesA(LPCSTR lpFileName, DWORD dwFileAttributes)
{
    if (!lpFileName)
        return FALSE;

    // 获取当前文件状态
    struct stat st;
    if (lstat(lpFileName, &st) != 0)
    {
        return FALSE;
    }

    // 处理只读属性 (在Windows中FILE_ATTRIBUTE_READONLY对应Linux的写权限)
    if (dwFileAttributes & FILE_ATTRIBUTE_READONLY)
    {
        // 清除写权限
        mode_t new_mode = st.st_mode & ~(S_IWUSR | S_IWGRP | S_IWOTH);
        if (chmod(lpFileName, new_mode) != 0)
        {
            return FALSE;
        }
    }
    else
    {
        // 设置写权限 (如果对象是文件且之前是只读的)
        if (!(st.st_mode & S_IWUSR))
        {
            mode_t new_mode = st.st_mode | S_IWUSR;
            if (chmod(lpFileName, new_mode) != 0)
            {
                return FALSE;
            }
        }
    }

    // 处理隐藏属性 (在Linux中以.开头的文件是隐藏文件)
    if (dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)
    {
        // 注意：在Linux中，重命名文件以添加前导点比较复杂，
        // 因为需要确保目标文件不存在且需要处理路径。
        // 这里简化处理，只在获取属性时检查文件名是否以.开头。
        // 实际应用中可能需要更复杂的处理。
    }

    // 处理目录属性
    if (dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
    {
        // 这个属性通常是只读的，由文件系统决定
        // 不需要特殊处理
    }

    return TRUE;
}

BOOL WINAPI SetFileAttributesW(LPCWSTR lpFileName, DWORD dwFileAttributes)
{
    std::string str;
    tostring(lpFileName, -1, str);
    return SetFileAttributesA(str.c_str(), dwFileAttributes);
}

BOOL WINAPI SetCurrentDirectoryA(LPCSTR lpPathName)
{
    std::string strPath = lpPathName;
    if (strPath[strPath.length() - 1] == '/')
        strPath = strPath.substr(0, strPath.length() - 1);
    return chdir(strPath.c_str()) == 0;
}

BOOL WINAPI SetCurrentDirectoryW(LPCWSTR lpPathName)
{
    std::string str;
    tostring(lpPathName, -1, str);
    return SetCurrentDirectoryA(str.c_str());
}

DWORD WINAPI GetCurrentDirectoryA(DWORD nBufferLength, LPSTR lpBuffer)
{
    char *ret = getcwd(lpBuffer, nBufferLength);
    if (!ret)
        return 0;
    return strlen(ret);
}

DWORD WINAPI GetCurrentDirectoryW(DWORD nBufferLength, LPWSTR lpBuffer)
{
    char cwd[PATH_MAX * 2];
    if (GetCurrentDirectoryA(PATH_MAX * 2, cwd) == 0)
        return 0;
    std::wstring wpath;
    towstring(cwd, -1, wpath);
    if (!lpBuffer)
        return wpath.length() + 1;
    if (nBufferLength <= wpath.length())
        return 0;
    memcpy(lpBuffer, wpath.c_str(), (wpath.length() + 1) * sizeof(wchar_t));
    return wpath.length() + 1;
}

BOOL CreateDirectoryA(LPCSTR lpPathName, LPSECURITY_ATTRIBUTES lpSecurityAttributes __attribute__((unused)))
{
    mode_t mode = 0755;
    BOOL ret = mkdir(lpPathName, mode) == 0;
    if (!ret)
    {
        if (errno == EEXIST)
        {
            SetLastError(ERROR_ALREADY_EXISTS);
        }
        else
        {
            SetLastError(ERROR_PATH_NOT_FOUND);
        }
    }
    else
    {
        SetLastError(NOERROR);
    }
    return ret;
}

BOOL CreateDirectoryW(LPCWSTR lpPathName, LPSECURITY_ATTRIBUTES lpSecurityAttributes)
{
    char szPath[MAX_PATH];
    if (0 == WideCharToMultiByte(CP_UTF8, 0, lpPathName, -1, szPath, MAX_PATH, nullptr, nullptr))
        return FALSE;
    return CreateDirectoryA(szPath, lpSecurityAttributes);
}

/* info structure for FindFirstFile handle */
typedef struct
{
    DWORD magic; /* magic number */
    DIR *dir;    /* handle to directory */
    char path[MAX_PATH];
    char name[MAX_PATH];         /* NT path used to open the directory */
    CRITICAL_SECTION cs;         /* crit section protecting this structure */
    FINDEX_SEARCH_OPS search_op; /* Flags passed to FindFirst.  */
    FINDEX_INFO_LEVELS level;    /* Level passed to FindFirst */
    UINT wildcard;               /* did the mask contain wildcard characters? */
} FIND_FIRST_INFO;
#define MASK_FILTER_ALL  0x80000000
#define FIND_FIRST_MAGIC 0xc0ffee11

static void file_name_AtoW(const char *name, wchar_t *buf, int len)
{
    MultiByteToWideChar(CP_UTF8, 0, name, -1, buf, len);
}

HANDLE
WINAPI
FindFirstFileA(_In_ LPCSTR lpFileName, _Out_ LPWIN32_FIND_DATAA lpFindFileData)
{
    return FindFirstFileExA(lpFileName, FindExInfoStandard, lpFindFileData, FindExSearchNameMatch, nullptr, 0);
}

HANDLE
WINAPI
FindFirstFileW(_In_ LPCWSTR lpFileName, _Out_ LPWIN32_FIND_DATAW lpFindFileData)
{
    return FindFirstFileExW(lpFileName, FindExInfoStandard, lpFindFileData, FindExSearchNameMatch, nullptr, 0);
}

BOOL WINAPI FindNextFileA(_In_ HANDLE hFindFile, _Out_ LPWIN32_FIND_DATAA lpFindFileData)
{
    if (hFindFile == INVALID_HANDLE_VALUE)
        return FALSE;

    FIND_FIRST_INFO *info = (FIND_FIRST_INFO *)hFindFile;
    if (info->magic != FIND_FIRST_MAGIC)
        return FALSE;
    BOOL bMatch = FALSE;
    EnterCriticalSection(&info->cs);
    for (;;)
    {
        struct dirent *entry = readdir(info->dir);
        if (!entry)
            break;
        if (info->wildcard & MASK_FILTER_ALL)
            bMatch = TRUE;
        else if (info->wildcard)
            bMatch = 0 == fnmatch(info->name, entry->d_name, 0);
        else if (info->level == 0)
            bMatch = stricmp(info->name, entry->d_name) == 0;
        if (!bMatch)
            continue;
        struct stat fileStat = {};
        std::stringstream path;
        path << info->path << "/" << entry->d_name;
        if (0 == stat(path.str().c_str(), &fileStat))
        {
            if (S_ISREG(fileStat.st_mode))
            {
                lpFindFileData->dwFileAttributes = FILE_ATTRIBUTE_ARCHIVE | FILE_ATTRIBUTE_NORMAL;
            }
            else if (S_ISDIR(fileStat.st_mode))
            {
                lpFindFileData->dwFileAttributes = FILE_ATTRIBUTE_DIRECTORY;
            }
            if (entry->d_name[0] == '.')
            {
                lpFindFileData->dwFileAttributes |= FILE_ATTRIBUTE_HIDDEN;
            }
            strcpy(lpFindFileData->cFileName, entry->d_name);
            strcpy(lpFindFileData->cAlternateFileName, "");
#ifdef __APPLE__
            TimeSpec2FileTime(fileStat.st_ctimespec, &lpFindFileData->ftCreationTime);
            TimeSpec2FileTime(fileStat.st_mtimespec, &lpFindFileData->ftLastWriteTime);
            TimeSpec2FileTime(fileStat.st_atimespec, &lpFindFileData->ftLastAccessTime);
#else
            TimeSpec2FileTime(fileStat.st_ctim, &lpFindFileData->ftCreationTime);
            TimeSpec2FileTime(fileStat.st_mtim, &lpFindFileData->ftLastWriteTime);
            TimeSpec2FileTime(fileStat.st_atim, &lpFindFileData->ftLastAccessTime);
#endif
            lpFindFileData->nFileSizeLow = fileStat.st_size & 0xffffffff;
            lpFindFileData->nFileSizeHigh = (fileStat.st_size & 0xffffffff00000000) >> 32;
            break;
        }
    }
    LeaveCriticalSection(&info->cs);
    return bMatch;
}

BOOL WINAPI FindNextFileW(_In_ HANDLE hFindFile, _Out_ LPWIN32_FIND_DATAW lpFindFileData)
{
    WIN32_FIND_DATAA dataA;
    BOOL ret = FindNextFileA(hFindFile, &dataA);
    if (ret)
    {
        lpFindFileData->dwFileAttributes = dataA.dwFileAttributes;
        lpFindFileData->ftCreationTime = dataA.ftCreationTime;
        lpFindFileData->ftLastWriteTime = dataA.ftLastWriteTime;
        lpFindFileData->ftLastAccessTime = dataA.ftLastAccessTime;
        lpFindFileData->nFileSizeLow = dataA.nFileSizeLow;
        lpFindFileData->nFileSizeHigh = dataA.nFileSizeHigh;
        file_name_AtoW(dataA.cFileName, lpFindFileData->cFileName, MAX_PATH);
        file_name_AtoW(dataA.cAlternateFileName, lpFindFileData->cAlternateFileName, 14);
    }
    return ret;
}

BOOL WINAPI FindClose(HANDLE hFindFile)
{
    if (hFindFile == INVALID_HANDLE_VALUE)
        return FALSE;
    FIND_FIRST_INFO *info = (FIND_FIRST_INFO *)hFindFile;
    if (info->magic != FIND_FIRST_MAGIC)
        return FALSE;
    closedir(info->dir);
    DeleteCriticalSection(&info->cs);
    HeapFree(GetProcessHeap(), 0, info);
    return TRUE;
}

/******************************************************************************
 *	FindFirstFileExA   (kernelbase.@)
 */
HANDLE WINAPI FindFirstFileExW(const wchar_t *filename, FINDEX_INFO_LEVELS level, void *data, FINDEX_SEARCH_OPS search_op, void *filter, DWORD flags)
{
    std::string str;
    tostring(filename, -1, str);

    WIN32_FIND_DATAW *dataW = (WIN32_FIND_DATAW *)data;
    WIN32_FIND_DATAA dataA;
    HANDLE handle = FindFirstFileExA(str.c_str(), level, &dataA, search_op, filter, flags);
    if (handle == INVALID_HANDLE_VALUE)
        return handle;
    if (dataW)
    {
        dataW->dwFileAttributes = dataA.dwFileAttributes;
        dataW->ftCreationTime = dataA.ftCreationTime;
        dataW->ftLastAccessTime = dataA.ftLastAccessTime;
        dataW->ftLastWriteTime = dataA.ftLastWriteTime;
        dataW->nFileSizeHigh = dataA.nFileSizeHigh;
        dataW->nFileSizeLow = dataA.nFileSizeLow;

        file_name_AtoW(dataA.cFileName, dataW->cFileName, ARRAYSIZE(dataW->cFileName));
        file_name_AtoW(dataA.cAlternateFileName, dataW->cAlternateFileName, ARRAYSIZE(dataW->cAlternateFileName));
    }
    return handle;
}

HANDLE WINAPI FindFirstFileExA(LPCSTR filename, FINDEX_INFO_LEVELS level, LPVOID data, FINDEX_SEARCH_OPS search_op, LPVOID filter __attribute__((unused)), DWORD flags)
{
    if (!filename)
        return INVALID_HANDLE_VALUE;
    std::string strName(filename);
    FIND_FIRST_INFO *info = NULL;
    char *name = (char *)strrchr(strName.c_str(), '/');
    if (!name || strlen(name) >= MAX_PATH + 2)
    {
        SLOG_FMTD("search_op not implemented 0x%08x\n", search_op);
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    *name = 0;
    name++;
    DIR *dir = opendir(strName.c_str());
    if (!dir)
    {
        SLOG_FMTD("search_op not implemented 0x%08x\n", search_op);
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }

    if (flags & ~FIND_FIRST_EX_LARGE_FETCH)
    {
        SLOG_FMTW("flags not implemented 0x%08x\n", flags);
    }
    if (search_op != FindExSearchNameMatch && search_op != FindExSearchLimitToDirectories)
    {
        SLOG_FMTW("search_op not implemented 0x%08x\n", search_op);
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }
    if (level != FindExInfoStandard && level != FindExInfoBasic)
    {
        SLOG_FMTW("info level %d not implemented\n", level);
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }

    void *buf = HeapAlloc(GetProcessHeap(), 0, sizeof(FIND_FIRST_INFO));
    if (!buf)
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        closedir(dir);
        return INVALID_HANDLE_VALUE;
    }
    info = (FIND_FIRST_INFO *)buf;
    InitializeCriticalSection(&info->cs);
    info->magic = FIND_FIRST_MAGIC;
    info->dir = dir;
    info->search_op = search_op;
    info->level = level;
    info->wildcard = strpbrk(name, "*?") != NULL;
    if (info->wildcard && strcmp(name, "*.*") == 0)
    {
        info->wildcard |= MASK_FILTER_ALL;
    }
    strcpy(info->path, strName.c_str());
    strcpy(info->name, name);
    // Fill the output parameter with the first matching file
    if (data)
    {
        if (!FindNextFileA((HANDLE)info, (LPWIN32_FIND_DATAA)data))
        {
            // No matching file found, cleanup and return INVALID_HANDLE_VALUE
            FindClose((HANDLE)info);
            return INVALID_HANDLE_VALUE;
        }
    }
    return (HANDLE)info;
}

BOOL WINAPI CopyFileW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName, BOOL bFailIfExists)
{
    std::string strFrom, strTo;
    tostring(lpExistingFileName, -1, strFrom);
    tostring(lpNewFileName, -1, strTo);
    return CopyFileA(strFrom.c_str(), strTo.c_str(), bFailIfExists);
}

#define BUFFER_SIZE 4096
BOOL WINAPI CopyFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, BOOL bFailIfExists)
{
    int src_fd, dest_fd;
    ssize_t bytes_read, bytes_written;
    char buffer[BUFFER_SIZE];

    if (bFailIfExists)
    {
        // Win32: fail when the destination already exists (any attributes).
        // NOTE: do NOT fold the comparison into the assignment —
        // `DWORD attr = GetFileAttributesA(...) != INVALID_FILE_ATTRIBUTES`
        // stores a 0/1 flag instead of the attribute bits.
        DWORD attr = GetFileAttributesA(lpNewFileName);
        if (attr != INVALID_FILE_ATTRIBUTES)
            return FALSE;
    }
    // 打开源文件
    if ((src_fd = open(lpExistingFileName, O_RDONLY)) == -1)
    {
        return FALSE;
    }

    // 创建目标文件
    if ((dest_fd = open(lpNewFileName, O_WRONLY | O_CREAT | O_TRUNC, 0644)) == -1)
    {
        close(src_fd);
        return FALSE;
    }

    // 读取并写入数据
    while ((bytes_read = read(src_fd, buffer, BUFFER_SIZE)) > 0)
    {
        bytes_written = write(dest_fd, buffer, bytes_read);
        if (bytes_written != bytes_read)
        {
            close(src_fd);
            close(dest_fd);
            return FALSE;
        }
    }

    // 关闭文件
    close(src_fd);
    close(dest_fd);

    return bytes_read != -1;
}

int CopyDirW(const wchar_t *src_dir, const wchar_t *dest_dir)
{
    std::string strFrom, strTo;
    tostring(src_dir, -1, strFrom);
    tostring(dest_dir, -1, strTo);
    return CopyDirA(strFrom.c_str(), strTo.c_str());
}

static int CopyDirPattern(const char *src_dir, const char *pattern, const char *dest_dir)
{
    DIR *dir;
    struct dirent *entry;
    struct stat stat_buf;
    // 打开源目录
    if ((dir = opendir(src_dir)) == NULL)
    {
        return -1;
    }

    // 创建目标目录
    if (mkdir(dest_dir, 0755) == -1 && errno != EEXIST)
    {
        closedir(dir);
        return -1;
    }

    // 遍历目录内容
    while ((entry = readdir(dir)) != NULL)
    {
        char src_path[MAX_PATH], dest_path[MAX_PATH];

        // 忽略 `.` 和 `..`
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
        {
            continue;
        }

        if (fnmatch(pattern, entry->d_name, 0) != 0)
        {
            continue;
        }
        // 构造完整路径
        snprintf(src_path, sizeof(src_path), "%s/%s", src_dir, entry->d_name);
        snprintf(dest_path, sizeof(dest_path), "%s/%s", dest_dir, entry->d_name);

        // 获取文件状态
        if (stat(src_path, &stat_buf) == -1)
        {
            continue;
        }

        // 递归处理目录
        if (S_ISDIR(stat_buf.st_mode))
        {
            if (CopyDirPattern(src_path, pattern, dest_path) == -1)
            {
                closedir(dir);
                return -1;
            }
        }
        else
        {
            // 复制文件
            if (!CopyFileA(src_path, dest_path, FALSE))
            {
                closedir(dir);
                return -1;
            }
        }
    }

    closedir(dir);
    return 0;
}

// 递归复制目录
int CopyDirA(const char *src_dir_0, const char *dest_dir)
{
    DIR *dir;
    struct dirent *entry;
    struct stat stat_buf;
    std::string strSrc(src_dir_0);
    // 打开源目录
    if ((dir = opendir(strSrc.c_str())) == NULL)
    {
        // in case of src_dir appended with *.*
        char *pattern = (char *)strrchr(strSrc.c_str(), '/');
        if (!pattern)
            return -1;
        pattern[0] = 0;
        pattern++;
        if (strcmp(pattern, "*.*") == 0)
        {
            return CopyDirA(strSrc.c_str(), dest_dir);
        }
        else
        {
            return CopyDirPattern(strSrc.c_str(), pattern, dest_dir);
        }
    }

    // 创建目标目录
    if (mkdir(dest_dir, 0755) == -1 && errno != EEXIST)
    {
        closedir(dir);
        return -1;
    }

    // 遍历目录内容
    while ((entry = readdir(dir)) != NULL)
    {
        char src_path[MAX_PATH], dest_path[MAX_PATH];

        // 忽略 `.` 和 `..`
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
        {
            continue;
        }

        // 构造完整路径
        snprintf(src_path, sizeof(src_path), "%s/%s", strSrc.c_str(), entry->d_name);
        snprintf(dest_path, sizeof(dest_path), "%s/%s", dest_dir, entry->d_name);

        // 获取文件状态
        if (stat(src_path, &stat_buf) == -1)
        {
            continue;
        }

        // 递归处理目录
        if (S_ISDIR(stat_buf.st_mode))
        {
            if (CopyDirA(src_path, dest_path) == -1)
            {
                closedir(dir);
                return -1;
            }
        }
        else
        {
            // 复制文件
            if (!CopyFileA(src_path, dest_path, FALSE))
            {
                closedir(dir);
                return -1;
            }
        }
    }

    closedir(dir);
    return 0;
}

#define TRASH_DIR_FILES "/.local/share/Trash/files/"
#define TRASH_DIR_INFO  "/.local/share/Trash/info/"

// 获取当前用户的 HOME 目录
static const char *get_home_dir()
{
    const char *home = getenv("HOME");
    return home ? home : ".";
}

// 生成唯一的目标路径（防止命名冲突）
static void generate_unique_filename(const char *trash_path, char *unique_path, size_t size)
{
    struct stat st;
    snprintf(unique_path, size, "%s", trash_path);
    int count = 1;

    while (stat(unique_path, &st) == 0)
    {
        snprintf(unique_path, size, "%s_%d", trash_path, count++);
    }
}

// 递归复制目录树（跨文件系统），用于 rename 失败(EXDEV)时的回退
static int copy_tree(const char *src, const char *dest)
{
    struct stat st;
    if (stat(src, &st) == -1)
        return -1;

    if (!S_ISDIR(st.st_mode))
    {
        // 单文件：直接用 CopyFileA
        return CopyFileA(src, dest, FALSE) ? 0 : -1;
    }

    // 目录：递归复制
    DIR *dir = opendir(src);
    if (!dir)
        return -1;

    if (mkdir(dest, 0755) == -1 && errno != EEXIST)
    {
        closedir(dir);
        return -1;
    }

    struct dirent *entry;
    int ret = 0;
    while ((entry = readdir(dir)) != NULL && ret == 0)
    {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;

        char src_path[MAX_PATH], dest_path[MAX_PATH];
        snprintf(src_path, sizeof(src_path), "%s/%s", src, entry->d_name);
        snprintf(dest_path, sizeof(dest_path), "%s/%s", dest, entry->d_name);

        struct stat sub_st;
        if (stat(src_path, &sub_st) == -1)
        {
            ret = -1;
            break;
        }
        if (S_ISDIR(sub_st.st_mode))
            ret = copy_tree(src_path, dest_path);
        else
            ret = CopyFileA(src_path, dest_path, FALSE) ? 0 : -1;
    }

    closedir(dir);
    return ret;
}

// 递归删除非空目录（内部使用，不写 trashinfo）
static int remove_tree(const char *path)
{
    struct stat st;
    if (stat(path, &st) == -1)
        return -1;

    if (!S_ISDIR(st.st_mode))
        return remove(path);

    DIR *dir = opendir(path);
    if (!dir)
        return -1;

    struct dirent *entry;
    int ret = 0;
    while ((entry = readdir(dir)) != NULL && ret == 0)
    {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;

        char full_path[MAX_PATH];
        snprintf(full_path, sizeof(full_path), "%s/%s", path, entry->d_name);

        struct stat sub_st;
        if (stat(full_path, &sub_st) == -1)
        {
            ret = -1;
            break;
        }
        if (S_ISDIR(sub_st.st_mode))
            ret = remove_tree(full_path);
        else
            ret = remove(full_path);
    }

    closedir(dir);
    if (ret == 0)
        ret = rmdir(path);
    return ret;
}

#ifndef __APPLE__
// 获取当前时间的 ISO 8601 格式
static void get_iso_time(char *buffer, size_t size)
{
    time_t now = time(NULL);
    struct tm *timeinfo = localtime(&now);
    strftime(buffer, size, "%Y-%m-%dT%H:%M:%S", timeinfo);
}
#endif //__APPLE__
// 移动文件或目录到回收站
static int move_to_trash(const char *path)
{
    struct stat st;
    if (stat(path, &st) == -1)
    {
        return -1;
    }

    const char *home = get_home_dir();
    char trash_path[1024], unique_trash_path[1024];

#ifdef __APPLE__
    // macOS: ~/.Trash/  (Finder 可直接识别)
    char trash_dir[1024];
    snprintf(trash_dir, sizeof(trash_dir), "%s/.Trash", home);
    mkdir(trash_dir, 0755); // 确保回收站目录存在

    snprintf(trash_path, sizeof(trash_path), "%s/.Trash/%s", home, basename((char *)path));
#else
    // Linux: ~/.local/share/Trash/files/ + .trashinfo (FreeDesktop 规范)
    char trash_files_dir[1024], trash_info_dir[1024];
    snprintf(trash_files_dir, sizeof(trash_files_dir), "%s%s", home, TRASH_DIR_FILES);
    snprintf(trash_info_dir, sizeof(trash_info_dir), "%s%s", home, TRASH_DIR_INFO);
    // 确保目录存在
    {
        char tmp[1024];
        snprintf(tmp, sizeof(tmp), "%s/.local", home);
        mkdir(tmp, 0755);
        snprintf(tmp, sizeof(tmp), "%s/.local/share", home);
        mkdir(tmp, 0755);
        snprintf(tmp, sizeof(tmp), "%s/.local/share/Trash", home);
        mkdir(tmp, 0755);
        mkdir(trash_files_dir, 0755);
        mkdir(trash_info_dir, 0755);
    }

    snprintf(trash_path, sizeof(trash_path), "%s%s%s", home, TRASH_DIR_FILES, basename((char *)path));
#endif

    generate_unique_filename(trash_path, unique_trash_path, sizeof(unique_trash_path));

    // 尝试 rename（同文件系统下会成功）
    if (rename(path, unique_trash_path) == -1)
    {
        // EXDEV: 跨文件系统，回退到复制+删除
        if (errno == EXDEV)
        {
            if (copy_tree(path, unique_trash_path) != 0)
                return -1;
            if (remove_tree(path) != 0)
                return -1;
        }
        else
        {
            return -1;
        }
    }

#ifndef __APPLE__
    // Linux: .trashinfo 文件名必须与 trash files/ 中的实际文件名一致
    char info_path[1024];
    const char *trash_base = strrchr(unique_trash_path, '/');
    trash_base = trash_base ? trash_base + 1 : unique_trash_path;
    snprintf(info_path, sizeof(info_path), "%s%s%s.trashinfo", home, TRASH_DIR_INFO, trash_base);
    FILE *info_file = fopen(info_path, "w");
    if (info_file)
    {
        char iso_time[32];
        get_iso_time(iso_time, sizeof(iso_time));
        fprintf(info_file, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", path, iso_time);
        fclose(info_file);
    }
#endif

    return 0;
}

BOOL WINAPI DeleteFileA(LPCSTR lpFileName)
{
    return remove(lpFileName) == 0;
}

BOOL WINAPI DeleteFileW(LPCWSTR lpFileName)
{
    std::string str;
    tostring(lpFileName, -1, str);
    return DeleteFileA(str.c_str());
}

// 递归删除非空目录
static int delete_non_empty_dir(const char *dir_path)
{
    DIR *dir;
    struct dirent *entry;
    char full_path[MAX_PATH];
    int ret = 0;

    // 打开目录
    dir = opendir(dir_path);
    if (!dir)
    {
        return -1;
    }

    // 遍历目录中的每个条目
    while ((entry = readdir(dir)) != NULL && ret == 0)
    {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
        {
            continue; // 跳过 "." 和 ".."
        }

        // 构造完整路径
        snprintf(full_path, sizeof(full_path), "%s/%s", dir_path, entry->d_name);

        struct stat st;
        if (stat(full_path, &st) == -1)
        {
            ret = -1;
            break;
        }

        if (S_ISDIR(st.st_mode))
        {
            // 递归删除子目录或删除文件
            ret = delete_non_empty_dir(full_path);
        }
        else
        {                            // 如果是文件
            ret = remove(full_path); // 删除文件
        }
    }

    // 关闭目录
    closedir(dir);
    if (ret == 0)
    {
        ret = rmdir(dir_path);
    }
    return ret;
}

int WINAPI DelDirA(const char *path, BOOL bAllowUndo)
{
    if (bAllowUndo)
    {
        return move_to_trash(path);
    }
    else
    {
        DWORD attr = GetFileAttributesA(path);
        if (attr == INVALID_FILE_ATTRIBUTES)
            return -1;
        if (attr & FILE_ATTRIBUTE_DIRECTORY)
            return delete_non_empty_dir(path);
        else
            return remove(path);
    }
}

int WINAPI DelDirW(const wchar_t *src_dir, BOOL bAllowUndo)
{
    std::string str;
    tostring(src_dir, -1, str);
    return DelDirA(str.c_str(), bAllowUndo);
}

BOOL WINAPI MoveFileA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName)
{
    if (!lpExistingFileName || !lpNewFileName)
    {
        return FALSE;
    }

    // Win32: moving a file onto itself is a successful no-op
    if (strcmp(lpExistingFileName, lpNewFileName) == 0)
    {
        return TRUE;
    }

    // Win32 MoveFile never replaces an existing destination (that behaviour
    // belongs to MoveFileEx + MOVEFILE_REPLACE_EXISTING), while POSIX
    // rename() silently overwrites. Guard the destination explicitly.
    if (GetFileAttributesA(lpNewFileName) != INVALID_FILE_ATTRIBUTES)
    {
        return FALSE;
    }

    // 使用posix的rename函数
    if (rename(lpExistingFileName, lpNewFileName) == 0)
    {
        return TRUE;
    }

    return FALSE;
}
BOOL WINAPI MoveFileW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName)
{
    std::string nameExisting, nameNew;
    tostring(lpExistingFileName, -1, nameExisting);
    tostring(lpNewFileName, -1, nameNew);
    return MoveFileA(nameExisting.c_str(), nameNew.c_str());
}

BOOL WINAPI MoveFileExA(LPCSTR lpExistingFileName, LPCSTR lpNewFileName, DWORD dwFlags)
{
    if (!lpExistingFileName || !lpNewFileName)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    // Win32 把"重启后再删/改"记在注册表里交给系统级延迟操作执行，POSIX 没有
    // 对应机制（也没有重启语义），明确拒绝而不是假装成功——否则调用方会以为
    // 文件已经处理掉了。
    if (dwFlags & MOVEFILE_DELAY_UNTIL_REBOOT)
    {
        SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
        return FALSE;
    }

    // 移动到自身是成功的空操作（与 MoveFileA 一致）
    if (strcmp(lpExistingFileName, lpNewFileName) == 0)
        return TRUE;

    // MoveFileEx 只有在给出 MOVEFILE_REPLACE_EXISTING 时才允许覆盖目标，
    // 而 POSIX rename() 总是静默覆盖，所以要先自己挡一次。
    if (!(dwFlags & MOVEFILE_REPLACE_EXISTING) && GetFileAttributesA(lpNewFileName) != INVALID_FILE_ATTRIBUTES)
    {
        SetLastError(ERROR_ALREADY_EXISTS);
        return FALSE;
    }

    // MOVEFILE_CREATE_HARDLINK 是"建硬链接"而不是"改名"，语义完全不同
    if (dwFlags & MOVEFILE_CREATE_HARDLINK)
    {
        if (link(lpExistingFileName, lpNewFileName) != 0)
        {
            SetLastError(ERROR_ACCESS_DENIED);
            return FALSE;
        }
        return TRUE;
    }

    // MOVEFILE_WRITE_THROUGH 要求返回前数据已经落到介质上。POSIX rename()
    // 本身是原子且对元数据有序的，但没有 fsync 就不保证数据页已下盘。
    // 这里不做 fsync：swinx 的调用方（WebKit 的缓存/插件路径）用它来避免
    // 崩溃后看到半截文件，而 rename 的原子性已经排除了"半截"这种状态。
    if (rename(lpExistingFileName, lpNewFileName) == 0)
        return TRUE;

    // 跨文件系统 rename 会返回 EXDEV。Windows 上这属于"需不需要复制"的问题：
    // 给了 MOVEFILE_COPY_ALLOWED 就复制再删源，否则失败。
    if (errno == EXDEV && (dwFlags & MOVEFILE_COPY_ALLOWED))
    {
        if (!CopyFileA(lpExistingFileName, lpNewFileName, !(dwFlags & MOVEFILE_REPLACE_EXISTING)))
            return FALSE;
        if (unlink(lpExistingFileName) != 0)
        {
            SetLastError(ERROR_ACCESS_DENIED);
            return FALSE;
        }
        return TRUE;
    }

    SetLastError(errno == ENOENT ? ERROR_FILE_NOT_FOUND : ERROR_ACCESS_DENIED);
    return FALSE;
}

BOOL WINAPI MoveFileExW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName, DWORD dwFlags)
{
    std::string nameExisting, nameNew;
    tostring(lpExistingFileName, -1, nameExisting);
    tostring(lpNewFileName, -1, nameNew);
    return MoveFileExA(nameExisting.c_str(), nameNew.c_str(), dwFlags);
}

BOOL WINAPI GetFileAttributesExA(LPCSTR lpFileName, GET_FILEEX_INFO_LEVELS fInfoLevelId, LPVOID lpFileInformation)
{
    if (!lpFileName || !lpFileInformation)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    // Win32 目前只定义了这一档（GetFileExMaxInfoLevel 是枚举上界，不是合法入参）
    if (fInfoLevelId != GetFileExInfoStandard)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    struct stat st;
    if (stat(lpFileName, &st) != 0)
    {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return FALSE;
    }

    // 属性位与 GetFileAttributesA 共用一套判定，避免两处口径漂移
    DWORD attributes = GetFileAttributesA(lpFileName);
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return FALSE;
    }

    WIN32_FILE_ATTRIBUTE_DATA *data = (WIN32_FILE_ATTRIBUTE_DATA *)lpFileInformation;
    data->dwFileAttributes = attributes;

    // POSIX 没有可移植的"创建时间"：Linux 要 statx 才拿得到 btime，macOS 有
    // st_birthtimespec，其它平台干脆没有。这里统一用 st_ctime 兜底（它是
    // inode 变更时间，在没有任何元数据改动时与创建时间相同），比填 0 更接近
    // 调用方"这个文件多老了"的预期。
    // 三处时间都按秒精度换算：带纳秒的字段名各平台不一致，而这里只是给
    // 调用方做"文件是否变过"的比较，秒级足够。
    struct timespec creationTime;
    creationTime.tv_sec = st.st_ctime;
    creationTime.tv_nsec = 0;
    TimeSpec2FileTime(creationTime, &data->ftCreationTime);

    struct timespec accessTime;
    accessTime.tv_sec = st.st_atime;
    accessTime.tv_nsec = 0;
    TimeSpec2FileTime(accessTime, &data->ftLastAccessTime);

    struct timespec writeTime;
    writeTime.tv_sec = st.st_mtime;
    writeTime.tv_nsec = 0;
    TimeSpec2FileTime(writeTime, &data->ftLastWriteTime);

    uint64_t size = (uint64_t)st.st_size;
    data->nFileSizeHigh = (DWORD)(size >> 32);
    data->nFileSizeLow = (DWORD)(size & 0xFFFFFFFFu);
    return TRUE;
}

BOOL WINAPI GetFileAttributesExW(LPCWSTR lpFileName, GET_FILEEX_INFO_LEVELS fInfoLevelId, LPVOID lpFileInformation)
{
    std::string name;
    tostring(lpFileName, -1, name);
    return GetFileAttributesExA(name.c_str(), fInfoLevelId, lpFileInformation);
}

BOOL WINAPI RemoveDirectoryA(LPCSTR lpPathName)
{
    if (!lpPathName)
    {
        return FALSE;
    }

    // 使用posix的rmdir函数
    if (rmdir(lpPathName) == 0)
    {
        return TRUE;
    }

    return FALSE;
}
BOOL WINAPI RemoveDirectoryW(LPCWSTR lpPathName)
{
    std::string name;
    tostring(lpPathName, -1, name);
    return RemoveDirectoryA(name.c_str());
}

struct _StdFileData : _FileData
{
    _StdFileData(int _fd)
    {
        fd = _fd;
    }
    virtual ~_StdFileData()
    {
        fd = -1;
    }
};
HANDLE WINAPI GetStdHandle(DWORD nStdHandle)
{
    static _StdFileData stdfdData[] = { { STDIN_FILENO }, { STDOUT_FILENO }, { STDERR_FILENO } };
    static _Handle stdfd[3] = { { FILE_OBJ, stdfdData + 0, nullptr }, { FILE_OBJ, stdfdData + 1, nullptr }, { FILE_OBJ, stdfdData + 2, nullptr } };
    switch (nStdHandle)
    {
    case STD_INPUT_HANDLE:
        return stdfd + 0;
    case STD_OUTPUT_HANDLE:
        return stdfd + 1;
    case STD_ERROR_HANDLE:
        return stdfd + 2;
    default:
        return INVALID_HANDLE_VALUE;
    }
}