#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>

#include "zoho_log.h"
#include "zoho_utils.h"
#if defined(Z_LOG_COMPRESS)
#include <zlib.h>
#endif
#include <pthread.h>

#define Z_LOG_FILE_MAX 1024
#define Z_LOG_NAME_SLACK 16

FILE *log_file;
Z_log Zlog ={0};

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;
static bool log_initialized = false;
// common static logconfig structure that the user can get using the function getZlogger() and configure the logging properties
static ZlogConfig logConfig;

#if defined(Z_HTTP_PUBLISH_ENABLE)
int NUM_LINES_TO_READ  = 100;
int numberOfLinesRead=0;
long sizeOfLogRead = 0;
#endif

#if defined(Z_LOG_COMPRESS)
bool enable_log_compression = true;
#define CHUNK 32768
void compressAndSaveFile(const char *sourceFileName, const char *compressedFileName) {
    gzFile compressedFile = gzopen(compressedFileName, "wb");
    FILE *sourceFile = fopen(sourceFileName, "rb");

    if (compressedFile == NULL || sourceFile == NULL) {
        if (compressedFile)
        {
         gzclose(compressedFile);
         printf("Zoho_log:can't create compress file %s",compressedFileName);
        }
        if (sourceFile)
        {
         fclose(sourceFile);
         printf("Zoho_log:can't able to open source file %s",sourceFileName);
        }
        return;
    }

    char buffer[CHUNK];
    size_t bytesRead;

    while ((bytesRead = fread(buffer, 1, sizeof(buffer), sourceFile)) > 0) {
        if (gzwrite(compressedFile, buffer, bytesRead) == 0) {
            printf("Zoho_log:compression error");
            break;
        }
    }

    gzclose(compressedFile);
    fclose(sourceFile);

    if (bytesRead != 0) {
      printf("Zoho_log:corrupted compressed file, removing it");
      remove(compressedFileName); 
      remove(sourceFileName);
    } else {
        remove(sourceFileName); 
    }
}
#endif

bool is_log_initialized(void)
{
    return log_initialized;
}

static void lock(void)
{
pthread_mutex_lock(&log_mutex);
}

static void unlock(void)
{
  pthread_mutex_unlock(&log_mutex);
}

void log_set_fp(FILE *fp)
{
  Zlog.fp = fp;
}

void log_set_level(int level)
{
  Zlog.level = level;
}

void log_set_quiet(int enable)
{
  Zlog.quiet = enable ? 1 : 0;
}

void log_set_fileLog(int enable)
{
  Zlog.fileLog = enable ? 1 : 0;
}

void log_set_logPath(char *path)
{
  Zlog.logPath = path;
}

void log_set_logPrefix(char *prefix)
{
  Zlog.logPrefix = prefix;
}

void log_set_maxLogSize(int size)
{
  Zlog.maxLogFileSize = size;
}

void log_set_maxRollingLog(int size)
{
  Zlog.maxRollingLogFile = size;
}

void log_initialize(ZlogConfig *logConfig)
{
  log_free();
  log_initialized = true;
  //TODO: make ERROR as default level
  log_set_level(Z_LOG_LEVEL);
  if (logConfig == NULL)
  {
#if defined(Z_LOGGING)
    log_set_fileLog(1);
    log_set_logPath(LOG_PATH);
    log_set_logPrefix(LOG_PREFIX);
    log_set_maxLogSize(MAX_LOG_FILE_SIZE);
    log_set_maxRollingLog(MAX_ROLLING_LOG_FILE);
#else
    log_set_quiet(1);
#endif 
  }
  else
  {
    log_set_quiet(logConfig->setQuiet);
    log_set_fileLog(logConfig->enableFileLog);
    (logConfig->logPath == NULL || !isStringValid(logConfig->logPath)) ? log_set_logPath(LOG_PATH) : log_set_logPath(logConfig->logPath);
    (logConfig->logPrefix == NULL || !isStringValid(logConfig->logPrefix)) ? log_set_logPrefix(LOG_PREFIX) : log_set_logPrefix(logConfig->logPrefix);
    if (logConfig->maxRollingLogFile < 0)
    {
      log_set_maxRollingLog(MAX_ROLLING_LOG_FILE);
      log_warn("maxRollingLogFile %d is invalid, continuing on the default %d", logConfig->maxRollingLogFile, MAX_ROLLING_LOG_FILE);
      if (LOG_WARN <= Zlog.level)
      {
        log_free();
      }
    }
    else
    {
      log_set_maxRollingLog(logConfig->maxRollingLogFile);
    }
    (logConfig->level >= 0 && logConfig->level <= 5) ? log_set_level(logConfig->level):log_set_level(Z_LOG_LEVEL);
    if(logConfig->logCompress == true)
    {
      #if defined(Z_LOG_COMPRESS)
      log_info("Enabled Log compression");
      if (LOG_INFO <= Zlog.level)
      {
        log_free();
      }
      enable_log_compression = true;
      #else
      log_warn("Log compression lib not included, continuing on without compression");
      if (LOG_WARN <= Zlog.level)
      {
        log_free();
      }
      #endif
    }
    else
    {
      #if defined(Z_LOG_COMPRESS)
      enable_log_compression = false;
      #endif
    }
    
    #if defined(Z_LOG_COMPRESS)
    if(enable_log_compression)
    {
      log_set_maxLogSize(logConfig->maxLogFileSize);
    }
    #endif
    if(logConfig->maxLogFileSize <= MAX_LOG_FILE_SIZE)
    {
      if(logConfig->maxLogFileSize <= MIN_LOG_FILE_SIZE)
      {
          log_set_maxLogSize(MIN_LOG_FILE_SIZE);
          log_warn("Log File size is lesserthan Mn file size \n continuing on default min size %d bytes",MIN_LOG_FILE_SIZE);
          if (LOG_WARN <= Zlog.level)
          {
            log_free();
          }
      }
      else
      {
        log_set_maxLogSize(logConfig->maxLogFileSize);
        log_info("Log File size: %d bytes",logConfig->maxLogFileSize);
        if (Zlog.level < LOG_INFO)
        {
          log_free();
        }
      }
    }
    else
    {
      log_warn("Log File size is greaterthan Max file size \n continuing on default max size %d bytes",MAX_LOG_FILE_SIZE);
      if (LOG_WARN <= Zlog.level)
      {
        log_free();
      }
      log_set_maxLogSize(MAX_LOG_FILE_SIZE);
    }
  }
  if (Zlog.fileLog)
  {
    if (strlen(Zlog.logPath) + strlen(Zlog.logPrefix) + Z_LOG_NAME_SLACK >= Z_LOG_FILE_MAX)
    {
      log_set_logPath(LOG_PATH);
      log_set_logPrefix(LOG_PREFIX);
      log_warn("Log path + prefix is too long (max %d characters), continuing on the default log location", Z_LOG_FILE_MAX - Z_LOG_NAME_SLACK - 1);
    }
    char currentLogFile[Z_LOG_FILE_MAX];
    snprintf(currentLogFile, sizeof(currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
    log_file = fopen(currentLogFile, "a");
    if (log_file)
    {
      log_set_fp(log_file);
    }
    else
    {
      log_set_fileLog(0);
      log_warn("Error opening log file. Please check the permissions");
      if (LOG_WARN <= Zlog.level)
      {
        log_free();
      }
    }
  }
}

void log_free()
{
  if (log_file)
  {
    fclose(log_file);
    log_file = NULL; 
  }
  Zlog.fp = NULL;
}

void log_log(int level, const char *file, int line, const char *fmt, ...)
{
  if (level < Zlog.level)
  {
    return;
  }

  /* Acquire lock */
  lock();

  /* Get current time */
  time_t t = time(NULL);
  struct tm ltBuf;
  struct tm *lt = localtime_r(&t, &ltBuf);

  /* Log to stderr */
  if (!Zlog.quiet)
  {
    va_list args;
    char buf[16];
    buf[strftime(buf, sizeof(buf), "%H:%M:%S", lt)] = '\0';
    // #ifdef LOG_USE_COLOR
    fprintf(
        stderr, "%s %s%-5s\x1b[0m \x1b[90m%s:%d:\x1b[0m ",
        buf, level_colors[level], level_names[level], file, line);
    // #else
    //     fprintf(stderr, "%s %-5s %s:%d: ", buf, level_names[level], file, line);
    // #endif
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fprintf(stderr, "\n");
    fflush(stderr);
  }

  /* Log to file */
  if (Zlog.fileLog)
  {
    va_list args;
    char buf[32];
    buf[strftime(buf, sizeof(buf), "%d %b %Y %X", lt)] = '\0';
    // buf[strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", lt)] = '\0';

    char currentLogFile[Z_LOG_FILE_MAX], tempFile[Z_LOG_FILE_MAX];
    int size = 0;
    if (Zlog.fp)
    {
      struct stat buf;
      fstat(fileno(Zlog.fp), &buf);
      size = buf.st_size;
      // Implementation to check if the file is currently available 
      if (buf.st_nlink == 0)
      {
        log_free();
      }
    }

    if (!Zlog.fp)
    {
      snprintf(currentLogFile, sizeof(currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
      log_file = fopen(currentLogFile, "a");
      if (log_file)
      {
        log_set_fp(log_file);
      }
      else
      {
        log_free();
        char *previousLogPath = NULL;
        previousLogPath = strdup(Zlog.logPath);
        Zlog.logPath = "./";
        snprintf(currentLogFile, sizeof(currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
        log_file = fopen(currentLogFile, "a");
        if (log_file)
        {
          log_set_fp(log_file);
        }
        else
        {
          log_set_fileLog(0);
        }
        free(previousLogPath);
      }
    }

    if (size > Zlog.maxLogFileSize)
    {
      log_free();

      if (Zlog.maxRollingLogFile == 0)
      {
        snprintf(currentLogFile, sizeof(currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
        remove(currentLogFile);
      }
      else
      {
        int i;
        for (i = (Zlog.maxRollingLogFile - 1); i >= 0; i--)
        {
          if (i == 0)
          {
            #if defined(Z_LOG_COMPRESS)
            if(enable_log_compression)
            {
              snprintf(currentLogFile, sizeof(currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, ".gz");
              char compLogFile[Z_LOG_FILE_MAX];
              snprintf(compLogFile, sizeof(compLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
              compressAndSaveFile(compLogFile,currentLogFile);
            }
            else{
              snprintf(currentLogFile, sizeof(currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
            }
            #else
            snprintf(currentLogFile, sizeof(currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
            #endif

          }
          else
          {
            #if defined(Z_LOG_COMPRESS)
            if(enable_log_compression)
            {
              snprintf(currentLogFile, sizeof(currentLogFile), "%s%s-%d%s", Zlog.logPath, Zlog.logPrefix, i, ".gz");
            }
            else{
              snprintf(currentLogFile, sizeof(currentLogFile), "%s%s-%d%s", Zlog.logPath, Zlog.logPrefix, i, LOG_FORMAT);
            }
            #else
            snprintf(currentLogFile, sizeof(currentLogFile), "%s%s-%d%s", Zlog.logPath, Zlog.logPrefix, i, LOG_FORMAT);
            #endif
          }
          #if defined(Z_LOG_COMPRESS)
          if(enable_log_compression)
          {
            snprintf(tempFile, sizeof(tempFile), "%s%s-%d%s", Zlog.logPath, Zlog.logPrefix, i + 1, ".gz");
          }
          else{
            snprintf(tempFile, sizeof(tempFile), "%s%s-%d%s", Zlog.logPath, Zlog.logPrefix, i + 1, LOG_FORMAT);
          }
          #else
          snprintf(tempFile, sizeof(tempFile), "%s%s-%d%s", Zlog.logPath, Zlog.logPrefix, i + 1, LOG_FORMAT);
          #endif
          rename(currentLogFile, tempFile);
        }
      }
      snprintf(currentLogFile, sizeof(currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
      log_file = fopen(currentLogFile, "a");
      log_set_fp(log_file);
    }

    if (Zlog.fp)
    {
      fprintf(Zlog.fp, "%s [%-5s] %s:%d: ", buf, level_names[level], file, line);
      va_start(args, fmt);
      vfprintf(Zlog.fp, fmt, args);
      va_end(args);
      fprintf(Zlog.fp, "\n");
      fflush(Zlog.fp);
    }
  }

  /* Release lock */
  unlock();
}

ZlogConfig *getZlogger()
{
  return &logConfig;
}

#if defined(Z_HTTP_PUBLISH_ENABLE)
cJSON * get_last_lines(FILE *fp, int num_lines,long long file_old_ending_position) {

    cJSON * log_json_array = cJSON_CreateArray();
    if (log_json_array == NULL) {
        log_error("Failed to create JSON array\n");
        return NULL;
    }
    log_debug("Lines requested to read by command: %d", num_lines);
    log_debug("Maximum bytes in a file allowed to read : %f KB", MAXIMUM_READ/1000.0);

    int lines_read = 0;
    long long window_start = 0;
    long long consumed_end = 0;

    if (fseek(fp, 0, SEEK_END) != 0) {
        cJSON_Delete(log_json_array);
        return NULL;
    }
    long long file_end = ftell(fp);
    // Lower bound: nothing that was already sent, and never more than MAXIMUM_READ bytes
    long long lower = file_old_ending_position;
    if (lower < 0 || lower > file_end) {
        lower = 0;                                   // log was truncated/rotated: start over
    }
    if (file_end - lower > MAXIMUM_READ) {
        lower = file_end - MAXIMUM_READ;
    }
    consumed_end = lower;
    window_start = lower;

    size_t win_len = (size_t)(file_end - lower);
    char *buf = (win_len > 0) ? malloc(win_len + 1) : NULL;
    if (buf != NULL) {
        size_t got = 0;
        if (fseek(fp, (long)lower, SEEK_SET) == 0) {
            got = fread(buf, 1, win_len, fp);
        }
        buf[got] = '\0';

        size_t end = got;
        while (end > 0 && buf[end - 1] != '\n') {
            end--;
        }

        size_t start = 0;
        int newlines = 0;
        for (size_t i = end; i-- > 1;) {
            if (buf[i - 1] == '\n' && ++newlines == num_lines) {
                start = i;
                break;
            }
        }
        if (newlines < num_lines && lower > 0) {
            int before = -1;
            if (fseek(fp, (long)(lower - 1), SEEK_SET) == 0) {
                before = fgetc(fp);
            }
            if (before != '\n') {
                char *nl = memchr(buf, '\n', end);
                start = (nl != NULL) ? (size_t)(nl - buf) + 1 : end;
            }
        }

        size_t pos = start;
        while (pos < end && lines_read < num_lines) {
            char *nl = memchr(buf + pos, '\n', end - pos);
            size_t len = (size_t)(nl - (buf + pos)) + 1;          // includes the '\n'
            char saved = buf[pos + len];
            buf[pos + len] = '\0';
            cJSON *string_json = cJSON_CreateString(buf + pos);
            buf[pos + len] = saved;
            if (string_json == NULL) {
                break;
            }
            cJSON_AddItemToArray(log_json_array, string_json);
            lines_read++;
            pos += len;
        }
        window_start = lower + (long long)start;
        consumed_end = lower + (long long)end;
        free(buf);
    }

    ZcloudLog.file_new_ending_position = consumed_end;
    numberOfLinesRead = lines_read;
    sizeOfLogRead = (long)((consumed_end - window_start)/1000);
    log_info("Cloud logging : size of file readed : %lld", consumed_end - window_start);
    log_info("Cloud Logging: Actual number of lines_readed : %d", lines_read);
    char sizeLengthString [100];
    snprintf(sizeLengthString, sizeof(sizeLengthString), "Number of lines read: %d Size of log read: %ld KB",numberOfLinesRead,sizeOfLogRead);
    cJSON_AddItemToArray(log_json_array,cJSON_CreateString(sizeLengthString));
    return log_json_array;

}

void initialize_cloud_log()
{
  if (ZcloudLog.file != NULL) {
      fclose(ZcloudLog.file);
      ZcloudLog.file = NULL;
  }
  if (!Zlog.fileLog || Zlog.logPath == NULL || Zlog.logPrefix == NULL) {
      log_debug("Cloud logging unavailable: file logging is disabled");
      return;
  }
  snprintf(ZcloudLog.currentLogFile, sizeof(ZcloudLog.currentLogFile), "%s%s%s", Zlog.logPath, Zlog.logPrefix, LOG_FORMAT);
  ZcloudLog.file = fopen(ZcloudLog.currentLogFile, "r");
  if (ZcloudLog.file == NULL) {
      log_error("Error opening log file %s for cloud logging", ZcloudLog.currentLogFile);
      return ;
  }
  ZcloudLog.file_old_ending_position = 0;
}

cJSON* get_cloud_log(){

    if(ZcloudLog.file == NULL){
        log_error("Error opening file");
        return NULL;
    }
    cJSON * log_json_array = NULL;
    fseek(ZcloudLog.file, 0, SEEK_END);
    ZcloudLog.file_new_ending_position = ftell(ZcloudLog.file);
    if ((ZcloudLog.file_new_ending_position>(Zlog.maxLogFileSize-5000)))
    {
        fclose(ZcloudLog.file);
        log_debug("Old File closed\n");
        ZcloudLog.file = fopen(ZcloudLog.currentLogFile, "r");
        if (ZcloudLog.file == NULL)
        {
            log_error("Error opening file");
            return NULL;
        }
        fseek(ZcloudLog.file, 0, SEEK_END);
        ZcloudLog.file_old_ending_position = 0;
        ZcloudLog.file_new_ending_position = ftell(ZcloudLog.file);
    }
    log_json_array =get_last_lines(ZcloudLog.file, NUM_LINES_TO_READ,ZcloudLog.file_old_ending_position);
    ZcloudLog.file_old_ending_position = ZcloudLog.file_new_ending_position;
    return log_json_array;
}

int cloud_logging_set_lines(char * line){
  int lines = atoi(line);
  if(lines<1){
    log_error("cloud logging: number of lines is invalid");
    return -1;
  }
  NUM_LINES_TO_READ = lines;
  return 0;
}

#endif