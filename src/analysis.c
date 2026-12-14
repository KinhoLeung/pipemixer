/* BS.1770-5 Annex 1/2, 48 kHz coefficients; EBU Tech 3341 time windows/gates.
 * Only diagnostic analyzers pay this cost. Ordinary mixer meters stay light. */
#include <math.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <spa/param/audio/raw.h>
#include "analysis.h"

#define HOP (ANALYSIS_RATE / 10)
#define GATES (ANALYSIS_MAX_SECONDS * 10u)
#define FFT_SIZE 2048u
const unsigned analysis_band_hz[ANALYSIS_BANDS]={32,50,80,125,200,315,500,800,1000,1600,2500,4000,6300,10000,16000,20000};
struct spectrum {
    float pcm[ANALYSIS_CHANNELS][FFT_SIZE], window[FFT_SIZE];
    double real[FFT_SIZE], imaginary[FFT_SIZE], cosine[FFT_SIZE/2], sine[FFT_SIZE/2], normalization;
    double bands[ANALYSIS_BANDS];
    unsigned at, frames, hop;
    bool ready;
};
struct biquad { double x1, x2, y1, y2; };
struct audio_analyzer {
    unsigned channels, hop, blocks, ring_at, fir_at, collect_hop, collect_blocks, collect_at;
    bool supported, paused, capped, integrated_dirty;
    uint64_t frames, integrated_frames, refreshed_at;
    double energy, collect_energy, rings[30], collected[4], weights[ANALYSIS_CHANNELS];
    double momentary, short_term, integrated, maximum_momentary, maximum_short_term;
    double *gates;
    unsigned n_gates;
    struct biquad shelf[ANALYSIS_CHANNELS], highpass[ANALYSIS_CHANNELS];
    float delay[ANALYSIS_CHANNELS][24];
    double pending[ANALYSIS_CHANNELS], displayed[ANALYSIS_CHANNELS], maximum[ANALYSIS_CHANNELS];
    struct spectrum *spectrum;
};
int audio_analyzer_spectrum(struct audio_analyzer *a, bool enabled) {
    if(!a)return -EAGAIN;
    if(!enabled){free(a->spectrum);a->spectrum=NULL;return 0;}
    if(a->spectrum)return 0;
    struct spectrum *s=calloc(1,sizeof(*s));if(!s)return -ENOMEM;
    for(unsigned i=0;i<FFT_SIZE;i++){s->window[i]=.5-.5*cos(2*M_PI*i/FFT_SIZE);s->normalization+=s->window[i]*s->window[i];}
    s->normalization*=FFT_SIZE*a->channels;
    for(unsigned i=0;i<FFT_SIZE/2;i++){s->cosine[i]=cos(2*M_PI*i/FFT_SIZE);s->sine[i]=-sin(2*M_PI*i/FFT_SIZE);}
    a->spectrum=s;return 0;
}
static void spectrum_calculate(struct audio_analyzer *a) {
    struct spectrum *s=a->spectrum;double bands[ANALYSIS_BANDS]={0};
    for(unsigned c=0;c<a->channels;c++) {
        for(unsigned i=0;i<FFT_SIZE;i++){s->real[i]=s->pcm[c][(s->at+i)%FFT_SIZE]*s->window[i];s->imaginary[i]=0;}
        for(unsigned i=1,j=0;i<FFT_SIZE;i++){unsigned bit=FFT_SIZE>>1;for(;j&bit;bit>>=1)j^=bit;j^=bit;
            if(i<j){double x=s->real[i];s->real[i]=s->real[j];s->real[j]=x;}}
        for(unsigned length=2;length<=FFT_SIZE;length*=2)for(unsigned start=0;start<FFT_SIZE;start+=length)
            for(unsigned j=0;j<length/2;j++){
                unsigned twiddle=j*FFT_SIZE/length,even=start+j,odd=even+length/2;
                double re=s->real[odd]*s->cosine[twiddle]-s->imaginary[odd]*s->sine[twiddle];
                double im=s->real[odd]*s->sine[twiddle]+s->imaginary[odd]*s->cosine[twiddle];
                s->real[odd]=s->real[even]-re;s->imaginary[odd]=s->imaginary[even]-im;
                s->real[even]+=re;s->imaginary[even]+=im;
            }
        for(unsigned i=1,band=0;i<=FFT_SIZE/2;i++){
            double hz=i*(double)ANALYSIS_RATE/FFT_SIZE;
            while(band+1<ANALYSIS_BANDS&&hz>=sqrt(analysis_band_hz[band]*(double)analysis_band_hz[band+1]))band++;
            bands[band]+=(s->real[i]*s->real[i]+s->imaginary[i]*s->imaginary[i])*(i==FFT_SIZE/2?1:2);
        }
    }
    for(unsigned i=0;i<ANALYSIS_BANDS;i++)s->bands[i]=bands[i]>0?10*log10(bands[i]/s->normalization):-INFINITY;
    s->ready=true;s->hop=0;
}
/* The 48-tap, four-phase interpolator in BS.1770-5 Annex 2. Floating point
 * needs neither the integer implementation's -12.04 dB nor its compensation. */
static const float fir[4][12] = {
    { .0017089843750f, .0109863281250f, -.0196533203125f, .0332031250000f,
      -.0594482421875f, .1373291015625f, .9721679687500f, -.1022949218750f,
      .0476074218750f, -.0266113281250f, .0148925781250f, -.0083007812500f },
    { -.0291748046875f, .0292968750000f, -.0517578125000f, .0891113281250f,
      -.1665039062500f, .4650878906250f, .7797851562500f, -.2003173828125f,
      .1015625000000f, -.0582275390625f, .0330810546875f, -.0189208984375f },
    { -.0189208984375f, .0330810546875f, -.0582275390625f, .1015625000000f,
      -.2003173828125f, .7797851562500f, .4650878906250f, -.1665039062500f,
      .0891113281250f, -.0517578125000f, .0292968750000f, -.0291748046875f },
    { -.0083007812500f, .0148925781250f, -.0266113281250f, .0476074218750f,
      -.1022949218750f, .9721679687500f, .1373291015625f, -.0594482421875f,
      .0332031250000f, -.0196533203125f, .0109863281250f, .0017089843750f },
};
static double loudness(double energy) { return energy > 0 ? -.691 + 10 * log10(energy) : -INFINITY; }
static double filter(struct biquad *s, double x, double b0, double b1, double b2, double a1, double a2) {
    double y = b0*x + b1*s->x1 + b2*s->x2 - a1*s->y1 - a2*s->y2;
    s->x2=s->x1; s->x1=x; s->y2=s->y1; s->y1=y; return y;
}
static void flush_denormals(struct biquad *s) {
    if (fabs(s->x1)<1e-20) s->x1=0;
    if (fabs(s->x2)<1e-20) s->x2=0;
    if (fabs(s->y1)<1e-20) s->y1=0;
    if (fabs(s->y2)<1e-20) s->y2=0;
}
static double weight(uint32_t position) {
    switch (position) {
    case SPA_AUDIO_CHANNEL_MONO: case SPA_AUDIO_CHANNEL_FL: case SPA_AUDIO_CHANNEL_FR: case SPA_AUDIO_CHANNEL_FC: return 1;
    case SPA_AUDIO_CHANNEL_RL: case SPA_AUDIO_CHANNEL_RR: case SPA_AUDIO_CHANNEL_SL: case SPA_AUDIO_CHANNEL_SR: case SPA_AUDIO_CHANNEL_RC: return 1.41;
    case SPA_AUDIO_CHANNEL_LFE: case SPA_AUDIO_CHANNEL_LFE2: return 0;
    default: return -1;
    }
}
struct audio_analyzer *audio_analyzer_create(unsigned channels, const uint32_t *positions) {
    if (!channels || channels>ANALYSIS_CHANNELS) return NULL;
    struct audio_analyzer *a=calloc(1,sizeof(*a)); if (!a) return NULL;
    a->gates=malloc((size_t)GATES*sizeof(*a->gates));
    if (!a->gates) { free(a); return NULL; }
    a->channels=channels; a->supported=true;
    for (unsigned c=0;c<channels;c++) {
        uint32_t position=positions?positions[c]:SPA_AUDIO_CHANNEL_UNKNOWN;
        if (position==SPA_AUDIO_CHANNEL_UNKNOWN || position==SPA_AUDIO_CHANNEL_NA) {
            if (channels==1) position=SPA_AUDIO_CHANNEL_MONO;
            else if (channels==2) position=c?SPA_AUDIO_CHANNEL_FR:SPA_AUDIO_CHANNEL_FL;
        }
        a->weights[c]=weight(position); if (a->weights[c]<0) { a->supported=false; a->weights[c]=0; }
    }
    audio_analyzer_reset(a); return a;
}
void audio_analyzer_destroy(struct audio_analyzer *a) { if(a){free(a->gates);free(a->spectrum);} free(a); }
void audio_analyzer_reset(struct audio_analyzer *a) {
    if(!a)return;
    a->hop=a->blocks=a->ring_at=a->fir_at=a->collect_hop=a->collect_blocks=a->collect_at=a->n_gates=0;
    a->frames=a->integrated_frames=a->refreshed_at=0; a->energy=a->collect_energy=0;
    a->capped=false; a->integrated_dirty=false;
    a->momentary=a->short_term=a->integrated=a->maximum_momentary=a->maximum_short_term=-INFINITY;
    memset(a->rings,0,sizeof(a->rings)); memset(a->collected,0,sizeof(a->collected));
    memset(a->shelf,0,sizeof(a->shelf)); memset(a->highpass,0,sizeof(a->highpass)); memset(a->delay,0,sizeof(a->delay));
    memset(a->pending,0,sizeof(a->pending)); memset(a->displayed,0,sizeof(a->displayed)); memset(a->maximum,0,sizeof(a->maximum));
    if(a->spectrum){a->spectrum->at=a->spectrum->frames=a->spectrum->hop=0;a->spectrum->ready=false;memset(a->spectrum->pcm,0,sizeof(a->spectrum->pcm));}
}
void audio_analyzer_pause(struct audio_analyzer *a, bool paused) {
    if(!a || a->paused==paused)return;
    a->paused=paused; a->collect_hop=a->collect_blocks=a->collect_at=0; a->collect_energy=0;
    memset(a->collected,0,sizeof(a->collected));
}
static void windows(struct audio_analyzer *a) {
    a->rings[a->ring_at]=a->energy/HOP; a->ring_at=(a->ring_at+1)%30;
    if(a->blocks<30)a->blocks++;
    if(a->blocks>=4) {
        double sum=0;for(unsigned i=0;i<4;i++)sum+=a->rings[(a->ring_at+30-1-i)%30];
        a->momentary=loudness(sum/4);a->maximum_momentary=fmax(a->maximum_momentary,a->momentary);
    }
    if(a->blocks==30) {
        double sum=0;for(unsigned i=0;i<30;i++)sum+=a->rings[i];
        a->short_term=loudness(sum/30);a->maximum_short_term=fmax(a->maximum_short_term,a->short_term);
    }
    a->energy=0; a->hop=0;
    for(unsigned c=0;c<a->channels;c++){flush_denormals(&a->shelf[c]);flush_denormals(&a->highpass[c]);}
}
void audio_analyzer_process(struct audio_analyzer *a, const float *pcm, size_t frames) {
    if(!a || !pcm)return;
    for(size_t f=0;f<frames;f++) {
        double energy=0;
        for(unsigned c=0;c<a->channels;c++) {
            float x=pcm[f*a->channels+c];if(!isfinite(x)||fabsf(x)<1e-30f)x=0;
            if(a->spectrum)a->spectrum->pcm[c][a->spectrum->at]=x;
            double y=filter(&a->shelf[c],x,1.53512485958697,-2.69169618940638,1.19839281085285,-1.69065929318241,.73248077421585);
            y=filter(&a->highpass[c],y,1,-2,1,-1.99004745483398,.99007225036621);
            energy+=a->weights[c]*y*y;
            unsigned at=a->fir_at;a->delay[c][at]=a->delay[c][at+12]=x;
            const float *history=a->delay[c]+at;
            double peak=fabsf(x);
            for(unsigned phase=0;phase<4;phase++) {
                double sum=0;for(unsigned k=0;k<12;k++)sum+=(double)fir[phase][k]*history[k];
                peak=fmax(peak,fabs(sum));
            }
            a->pending[c]=fmax(a->pending[c],peak);a->maximum[c]=fmax(a->maximum[c],peak);
        }
        a->fir_at=a->fir_at?a->fir_at-1:11; a->frames++;a->energy+=energy;
        if(a->spectrum){struct spectrum *s=a->spectrum;s->at=(s->at+1)%FFT_SIZE;if(s->frames<FFT_SIZE)s->frames++;
            if(++s->hop>=HOP&&s->frames==FFT_SIZE)spectrum_calculate(a);}
        if(++a->hop==HOP)windows(a);
        if(!a->paused&&!a->capped&&a->supported) {
            a->integrated_frames++;a->collect_energy+=energy;
            if(++a->collect_hop==HOP) {
                a->collected[a->collect_at]=a->collect_energy/HOP;a->collect_at=(a->collect_at+1)%4;
                a->collect_energy=0;a->collect_hop=0;if(a->collect_blocks<4)a->collect_blocks++;
                if(a->collect_blocks==4&&a->n_gates<GATES) {
                    double sum=0;for(unsigned i=0;i<4;i++)sum+=a->collected[i];
                    a->gates[a->n_gates++]=sum/4;a->integrated_dirty=true;
                }
            }
            if(a->integrated_frames>=(uint64_t)ANALYSIS_MAX_SECONDS*ANALYSIS_RATE)a->capped=true;
        }
    }
}
static void integrated(struct audio_analyzer *a, bool final) {
    if(!a->integrated_dirty || (!final&&a->n_gates>1&&a->frames-a->refreshed_at<ANALYSIS_RATE))return;
    const double absolute=pow(10,(-70+.691)/10); double sum=0;unsigned n=0;
    for(unsigned i=0;i<a->n_gates;i++)if(a->gates[i]>absolute){sum+=a->gates[i];n++;}
    double threshold=n?fmax(absolute,sum/n*.1):absolute;sum=0;n=0;
    for(unsigned i=0;i<a->n_gates;i++)if(a->gates[i]>threshold){sum+=a->gates[i];n++;}
    a->integrated=n?loudness(sum/n):-INFINITY;a->refreshed_at=a->frames;a->integrated_dirty=false;
}
void audio_analyzer_step(struct audio_analyzer *a) {
    if(!a)return;
    for(unsigned c=0;c<a->channels;c++){a->displayed[c]=a->pending[c];a->pending[c]=0;}
}
void audio_analyzer_snapshot(struct audio_analyzer *a, struct analysis_snapshot *s, bool final) {
    *s=(struct analysis_snapshot){.momentary=-INFINITY,.short_term=-INFINITY,.integrated=-INFINITY,
        .maximum_momentary=-INFINITY,.maximum_short_term=-INFINITY};
    if(!a)return;
    integrated(a,final);
    s->supported=a->supported;s->paused=a->paused;s->capped=a->capped;s->channels=a->channels;s->rate=ANALYSIS_RATE;
    s->frames=a->frames;s->integrated_frames=a->integrated_frames;
    if(a->supported){s->momentary=a->momentary;s->short_term=a->short_term;s->integrated=a->integrated;
        s->maximum_momentary=a->maximum_momentary;s->maximum_short_term=a->maximum_short_term;}
    memcpy(s->true_peak,a->displayed,sizeof(s->true_peak));memcpy(s->maximum_true_peak,a->maximum,sizeof(s->maximum_true_peak));
    s->spectrum_enabled=a->spectrum!=NULL;
    if(a->spectrum){s->spectrum_ready=a->spectrum->ready;memcpy(s->spectrum_dbfs,a->spectrum->bands,sizeof(s->spectrum_dbfs));}
}
