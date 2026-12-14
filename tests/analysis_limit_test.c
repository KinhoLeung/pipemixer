#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "analysis.h"
int main(void){
    /* Compile with a five-second limit: exercise the same boundary without
     * pretending that a unit test establishes 24-hour runtime resource use. */
    assert(ANALYSIS_MAX_SECONDS==5);struct audio_analyzer *a=audio_analyzer_create(1,NULL);assert(a);float pcm[4800];
    for(unsigned i=0;i<4800;i++)pcm[i]=.1*sin(2*M_PI*1000*i/48000);
    for(unsigned i=0;i<50;i++)audio_analyzer_process(a,pcm,4800);
    struct analysis_snapshot first,next;audio_analyzer_snapshot(a,&first,true);assert(first.capped&&first.integrated_frames==5*48000&&isfinite(first.integrated));
    for(unsigned i=0;i<4800;i++)pcm[i]*=9;
    for(unsigned i=0;i<40;i++)audio_analyzer_process(a,pcm,4800);
    audio_analyzer_snapshot(a,&next,true);assert(next.capped&&next.integrated_frames==first.integrated_frames&&next.frames==9*48000);
    assert(next.integrated==first.integrated&&next.momentary>-5&&next.maximum_true_peak[0]>.89);
    audio_analyzer_reset(a);audio_analyzer_snapshot(a,&next,true);assert(!next.capped&&!next.frames&&!next.integrated_frames&&!isfinite(next.integrated));
    audio_analyzer_destroy(a);puts("PASS integrated storage/time cap, continued live metering and reset after the cap");return 0;
}
