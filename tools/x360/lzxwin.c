#include <stdlib.h>
#include <string.h>
#include "system.h"
#include "lzx.h"
struct mfile { unsigned char *buf; size_t len, pos; };
static struct mspack_file *mopen(struct mspack_system *s, const char *f, int m){return NULL;}
static void mclose(struct mspack_file *f){}
static int mread(struct mspack_file *f, void *b, int n){struct mfile*m=(struct mfile*)f; size_t r=m->len-m->pos; if((size_t)n<r) r=n; memcpy(b,m->buf+m->pos,r); m->pos+=r; return (int)r;}
static int mwrite(struct mspack_file *f, void *b, int n){struct mfile*m=(struct mfile*)f; size_t r=m->len-m->pos; if((size_t)n<r) r=n; memcpy(m->buf+m->pos,b,r); m->pos+=r; return n;}
static int mseek(struct mspack_file *f, off_t o, int mode){return 0;}
static off_t mtell(struct mspack_file *f){return ((struct mfile*)f)->pos;}
static void mmsg(struct mspack_file *f, const char *fmt, ...){}
static void *mal(struct mspack_system *s, size_t n){return calloc(n,1);}
static void mfree(void *p){free(p);}
static void mcopy(void *a, void *b, size_t n){memcpy(b,a,n);}
/* decompress src into dst (dlen) with window preloaded by win (wlen) */
int lzx_win(unsigned char*src,size_t slen,unsigned char*dst,size_t dlen,int wb,unsigned char*win,size_t wlen){
  struct mfile in={src,slen,0}, out={dst,dlen,0};
  struct mspack_system sys={mopen,mclose,mread,mwrite,mseek,mtell,mmsg,mal,mfree,mcopy,NULL};
  struct lzxd_stream *l=lzxd_init(&sys,(struct mspack_file*)&in,(struct mspack_file*)&out,wb,0,0x8000,dlen,0);
  if(!l) return -1;
  unsigned ws=1u<<wb;
  if(win){ memset(l->window,0,ws-wlen); memcpy(l->window+ws-wlen,win,wlen); l->ref_data_size=ws; }
  int r=lzxd_decompress(l,dlen); lzxd_free(l); return r;
}
