#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "recording-session.h"

char *capture_default_directory(void) { return strdup("/unused-recording-library"); }
static void manifest(const char *directory, const char *frames, const char *pattern, bool close_json) {
    char path[4096]; snprintf(path, sizeof(path), "%s/session.json", directory);
    FILE *f = fopen(path, "w"); assert(f);
    fprintf(f, "{\"version\":1,\"mode\":\"recording\",\"rate\":48000,\"channels_per_track\":2,"
        "\"sample_format\":\"float32-le\",\"start_frame\":0,\"end_frame\":64,\"frames_per_track\":%s,"
        "\"complete\":true,\"segment_frames\":64,\"parts\":1,\"last_part_frames\":64,\"error\":\"\","
        "\"tracks\":[{\"index\":1,\"source\":\"中文轨道\",\"file_pattern\":\"%s\",\"gap_frames\":0}]%s",
        frames, pattern, close_json ? "}" : "");
    assert(fclose(f) == 0);
}
static void u32(unsigned char *p, unsigned v) { for (unsigned i = 0; i < 4; i++) p[i] = v >> (i * 8); }
static void wave(const char *directory) {
    unsigned char data[56 + 64 * 8] = {0};
    memcpy(data, "RIFF", 4); u32(data+4, sizeof(data)-8); memcpy(data+8, "WAVEfmt ", 8);
    u32(data+16, 16); data[20]=3; data[22]=2; u32(data+24, 48000); u32(data+28, 384000); data[32]=8; data[34]=32;
    memcpy(data+36, "fact", 4); u32(data+40, 4); u32(data+44, 64); memcpy(data+48, "data", 4); u32(data+52, 512);
    char path[4096]; snprintf(path, sizeof(path), "%s/track01-part0001.wav", directory);
    FILE *f=fopen(path,"wb"); assert(f); assert(fwrite(data,1,sizeof(data),f)==sizeof(data)); assert(fclose(f)==0);
}
int main(void) {
    char root[]="/tmp/pipemixer-recording-session-XXXXXX"; assert(mkdtemp(root));
    struct recorded_session session; const char *pattern="track01-part%04u.wav";
    manifest(root,"64",pattern,true); assert(recorded_session_load(root,&session)==0);
    assert(session.frames==64 && session.count==1 && session.complete && !strcmp(session.tracks[0].source,"中文轨道"));
    wave(root); int dir=open(root,O_RDONLY|O_DIRECTORY); assert(dir>=0); uint64_t offset;
    int fd=recorded_part_open(dir,&session,0,1,&offset); assert(fd>=0 && offset==56); close(fd);
    assert(recorded_part_open(dir,&session,1,1,&offset)==-EINVAL);
    char path[4096];snprintf(path,sizeof(path),"%s/track01-part0001.wav",root);
    assert(truncate(path,80)==0);assert(recorded_part_open(dir,&session,0,1,&offset)==-EINVAL);
    unlink(path);assert(symlink("/etc/passwd",path)==0);assert(recorded_part_open(dir,&session,0,1,&offset)<0);unlink(path);
    const char *invalid[]={"18446744073709551616","-1","1.5","64e0","999999999999999999999999999","65"};
    for(unsigned i=0;i<sizeof(invalid)/sizeof(*invalid);i++){manifest(root,invalid[i],pattern,true);assert(recorded_session_load(root,&session)<0);}
    manifest(root,"64","../../outside.wav",true);assert(recorded_session_load(root,&session)<0);
    manifest(root,"64",pattern,false);assert(recorded_session_load(root,&session)<0);
    snprintf(path,sizeof(path),"%s/session.json",root);unlink(path);assert(symlink("/etc/passwd",path)==0);assert(recorded_session_load(root,&session)<0);unlink(path);
    close(dir);assert(rmdir(root)==0);
    puts("PASS recording metadata, overflow/truncation, track bounds, WAV sizes and symlink guards");return 0;
}
