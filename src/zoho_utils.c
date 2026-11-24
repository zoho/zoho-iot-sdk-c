#include "zoho_utils.h"
#include <cJSON.h>
#include "zoho_log.h"
#include "sdk_version.h"
void cloneString(char **clone, char *source)
{
    if (source == NULL) {
        *clone = NULL;
        return;
    }

    size_t length = strlen(source);
    *clone = (char *)malloc((length + 1) * sizeof(char)); // +1 for the null terminator
    if (*clone == NULL) {
        // Failed to allocate memory
        log_error("Failed to allocate memory for string clone");
        return;
    }

    strcpy(*clone, source);
}

char *trim(char *s)
{
  int l = strlen(s);

  while (l > 0 && isspace((unsigned char)s[l - 1]))
  {
    --l;
  }
  while (*s && isspace((unsigned char)*s))
  {
    ++s, --l;
  }
  return strndup(s, l);
}

int isStringValid(char *string)
{
  return (string == NULL || strcmp(string, "") == 0) ? 0 : 1;
}

int getRetryInterval(int curr_delay)
{
  if ( curr_delay <= 0)
  {
    return MIN_RETRY_INTERVAL;
  }
  if (curr_delay < MAX_RETRY_INTERVAL)
  {
    curr_delay = curr_delay * 2;
    return (int)curr_delay;
  }
  else
  {
    return MAX_RETRY_INTERVAL;
  }
}

 char *getSdkVersion(){
   return strdup(Z_SDK_VERSION);

 }

static void copyOsReleaseValue(const char *value, char *out, size_t outSize)
{
    size_t len = strcspn(value, "\r\n");
    if (len >= 2 && (value[0] == '"' || value[0] == '\'') && value[len - 1] == value[0]) {
        value++;
        len -= 2;
    } else if (len >= 1 && (value[0] == '"' || value[0] == '\'')) {
        value++;
        len--;
    }
    if (len > outSize - 1) {
        len = outSize - 1;
    }
    memcpy(out, value, len);
    out[len] = '\0';
}

 bool getOsnameOsversion(char * osName, size_t osNameSize, char * osVersion, size_t osVersionSize){

    FILE *fp;
    char line[1024];
    bool name = false;
    bool version = false;

    if (osName == NULL || osNameSize == 0 || osVersion == NULL || osVersionSize == 0) {
        return false;
    }

    fp = fopen("/etc/os-release", "r");
    if (fp == NULL) {
        log_error("Error opening file");
        return false;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strncmp(line, "NAME=", 5) == 0) {
            copyOsReleaseValue(line + 5, osName, osNameSize);
            name = true;
        } else if (strncmp(line, "VERSION=", 8) == 0) {
            copyOsReleaseValue(line + 8, osVersion, osVersionSize);
            version = true;
        }
        if (name && version) {
            break;
        }
    }

    fclose(fp);

    if (!name || !version) {
      log_error("Error in finding os name and version");
      return false;
    }
    log_debug("Os_name and version got successfully -> Os_name = %s -> Os_version = %s",osName,osVersion);
    return true;


 }