#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <spa/param/audio/raw.h>
#include "analysis.h"

static void tone(struct audio_analyzer *a, unsigned channels, const double *levels, double seconds, double hz, double phase) {
    float pcm[4800*ANALYSIS_CHANNELS]; uint64_t total=llround(seconds*ANALYSIS_RATE);
    for(uint64_t at=0;at<total;) {
        unsigned n=total-at>4800?4800:total-at;
        for(unsigned f=0;f<n;f++)for(unsigned c=0;c<channels;c++)
            pcm[f*channels+c]=pow(10,levels[c]/20)*sin(2*M_PI*hz*(at+f)/ANALYSIS_RATE+phase);
        audio_analyzer_process(a,pcm,n);at+=n;
    }
}
static struct analysis_snapshot snapshot(struct audio_analyzer *a){struct analysis_snapshot s;audio_analyzer_snapshot(a,&s,true);return s;}
static void close_to(double a,double b,double tolerance){if(fabs(a-b)>tolerance){fprintf(stderr,"expected %.5f, got %.5f\n",b,a);abort();}}
int main(void) {
    uint32_t stereo[]={SPA_AUDIO_CHANNEL_FL,SPA_AUDIO_CHANNEL_FR};
    struct audio_analyzer *a=audio_analyzer_create(2,stereo);assert(a);
    double level[]={-23,-23};tone(a,2,level,.3,1000,0);assert(!isfinite(snapshot(a).momentary));
    tone(a,2,level,2.7,1000,0);struct analysis_snapshot s=snapshot(a);
    close_to(s.momentary,-23,.1);close_to(s.short_term,-23,.1);close_to(s.integrated,-23,.1);
    assert(s.frames==144000);puts("PASS EBU stereo 1 kHz calibration and complete 400 ms / 3 s windows");fflush(stdout);
    audio_analyzer_reset(a);level[0]=level[1]=-33;tone(a,2,level,3.2,1000,0);s=snapshot(a);close_to(s.integrated,-33,.1);
    /* EBU Tech 3341 cases 3/4: both relative and absolute gating. */
    audio_analyzer_reset(a);level[0]=level[1]=-72;tone(a,2,level,10,1000,0);
    level[0]=level[1]=-36;tone(a,2,level,10,1000,0);
    level[0]=level[1]=-23;tone(a,2,level,60,1000,0);
    level[0]=level[1]=-36;tone(a,2,level,10,1000,0);
    level[0]=level[1]=-72;tone(a,2,level,10,1000,0);
    s=snapshot(a);close_to(s.integrated,-23,.1);puts("PASS EBU absolute -70 LUFS and relative -10 LU gates");fflush(stdout);
    audio_analyzer_reset(a);level[0]=level[1]=-26;tone(a,2,level,20,1000,0);
    level[0]=level[1]=-20;tone(a,2,level,20.1,1000,0);
    level[0]=level[1]=-26;tone(a,2,level,20,1000,0);close_to(snapshot(a).integrated,-23,.1);
    double held=snapshot(a).integrated;uint64_t recorded=snapshot(a).integrated_frames;
    audio_analyzer_pause(a,true);level[0]=level[1]=-5;tone(a,2,level,3,1000,0);s=snapshot(a);
    close_to(s.integrated,held,1e-10);assert(s.integrated_frames==recorded);assert(s.momentary>-5.1);
    audio_analyzer_pause(a,false);level[0]=level[1]=-26;tone(a,2,level,.3,1000,0);
    close_to(snapshot(a).integrated,held,1e-10);puts("PASS exact integrated gate recalculation and pause/resume window isolation");fflush(stdout);
    audio_analyzer_reset(a);
    for(unsigned i=0;i<5;i++){level[0]=level[1]=-20;tone(a,2,level,1.34,1000,0);level[0]=level[1]=-30;tone(a,2,level,1.66,1000,0);}
    close_to(snapshot(a).short_term,-23,.1);
    audio_analyzer_reset(a);
    for(unsigned i=0;i<25;i++){level[0]=level[1]=-20;tone(a,2,level,.18,1000,0);level[0]=level[1]=-30;tone(a,2,level,.22,1000,0);}
    close_to(snapshot(a).momentary,-23,.1);puts("PASS EBU modulated short-term and momentary loudness windows");fflush(stdout);
    /* EBU Tech 3341 true-peak cases 15..19, including intersample overload. */
    const unsigned denominators[]={4,4,6,8,4};const double phases[]={0,45,60,67.5,45};
    for(unsigned t=0;t<5;t++){
        audio_analyzer_reset(a);double amplitude=t==4?1.41:.5;level[0]=level[1]=20*log10(amplitude);
        /* Taper avoids counting a discontinuous start/end as the sine peak. */
        float pcm[48000*2];
        for(unsigned f=0;f<48000;f++){
            double envelope=f<480?f/480.:f>=47520?(47999-f)/480.:1;
            float x=amplitude*envelope*sin(2*M_PI*f/denominators[t]+phases[t]*M_PI/180);
            pcm[f*2]=pcm[f*2+1]=x;
        }
        audio_analyzer_process(a,pcm,48000);float zero[64]={0};audio_analyzer_process(a,zero,32);s=snapshot(a);
        double tp=20*log10(s.maximum_true_peak[0]);double expected=t==4?3:-6;
        assert(tp>=expected-.4&&tp<=expected+.2);
        if(t==4)assert(s.maximum_true_peak[0]>1.35);
    }
    puts("PASS EBU 15..19 true-peak tolerance, intersample peaks and >0 dBTP");fflush(stdout);
    assert(audio_analyzer_spectrum(a,true)==0);audio_analyzer_reset(a);
    float anti[4800*2];for(unsigned i=0;i<4800;i++){anti[2*i]=.5*sin(2*M_PI*1000*i/48000);anti[2*i+1]=-anti[2*i];}
    audio_analyzer_process(a,anti,4800);s=snapshot(a);assert(s.spectrum_ready);
    unsigned strongest=0;for(unsigned i=1;i<ANALYSIS_BANDS;i++)if(s.spectrum_dbfs[i]>s.spectrum_dbfs[strongest])strongest=i;
    assert(analysis_band_hz[strongest]==1000);close_to(s.spectrum_dbfs[strongest],-9.0309,.1);
    audio_analyzer_reset(a);assert(!snapshot(a).spectrum_ready);assert(audio_analyzer_spectrum(a,false)==0);assert(!snapshot(a).spectrum_enabled);
    puts("PASS normalized Hann spectrum, anti-phase stereo power and enable/reset/disable");fflush(stdout);
    audio_analyzer_reset(a);float extreme[4800*2];
    for(unsigned i=0;i<4800;i++)extreme[2*i]=extreme[2*i+1]=(double)FLT_MAX*1.41*sin(M_PI/2*i+M_PI/4);
    audio_analyzer_process(a,extreme,4800);s=snapshot(a);assert(isfinite(s.maximum_true_peak[0])&&s.maximum_true_peak[0]>FLT_MAX);
    audio_analyzer_reset(a);float invalid[]={NAN,INFINITY,-INFINITY,NAN};audio_analyzer_process(a,invalid,2);s=snapshot(a);assert(s.maximum_true_peak[0]==0&&s.maximum_true_peak[1]==0);
    puts("PASS nonfinite input isolation and finite true peaks above the F32 range");fflush(stdout);
    audio_analyzer_destroy(a);
    uint32_t surround[]={SPA_AUDIO_CHANNEL_FL,SPA_AUDIO_CHANNEL_FR,SPA_AUDIO_CHANNEL_FC,SPA_AUDIO_CHANNEL_RL,SPA_AUDIO_CHANNEL_RR,SPA_AUDIO_CHANNEL_LFE};
    a=audio_analyzer_create(6,surround);double levels[]={-28,-28,-24,-30,-30,0};tone(a,6,levels,3.2,1000,0);
    close_to(snapshot(a).integrated,-23,.1);audio_analyzer_destroy(a);
    uint32_t unknown[]={SPA_AUDIO_CHANNEL_AUX0,SPA_AUDIO_CHANNEL_AUX1,SPA_AUDIO_CHANNEL_AUX2};
    a=audio_analyzer_create(3,unknown);assert(a&&!snapshot(a).supported);audio_analyzer_destroy(a);
    puts("PASS surround gains, LFE exclusion, unsupported channel-map reporting");
    return 0;
}
