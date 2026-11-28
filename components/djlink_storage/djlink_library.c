#include "djlink_library.h"
#include "djlink_audio_mp3_build.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <sys/stat.h>
#include <errno.h>
#include <dirent.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#define mkdir_mode(p) _mkdir(p)
#define sync_file(f) _commit(_fileno(f))
#else
#include <unistd.h>
#define mkdir_mode(p) mkdir(p,0775)
#define sync_file(f) fsync(fileno(f))
#endif
#define INDEX_CAP (64u+4u*(DJLINK_MP3_INDEX_MAX_FRAMES+1u))
static uint32_t get32(const uint8_t *p) {return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint64_t get64(const uint8_t *p) {return get32(p)|((uint64_t)get32(p+4)<<32);}
static void put32(uint8_t *p,uint32_t n) {for(unsigned i=0;i<4;++i)p[i]=(uint8_t)(n>>(i*8));}
static void put64(uint8_t *p,uint64_t n) {put32(p,(uint32_t)n);put32(p+4,(uint32_t)(n>>32));}
void djlink_library_free(djlink_library_t *l,const djlink_library_ops_t *o)
{if(l && o) {o->deallocate(l->entries);memset(l,0,sizeof(*l));}}
bool djlink_library_dirty(const djlink_library_ops_t *o)
{uint8_t b[48]={0};put32(b,1);return o && o->trust_write(o->context,b);}
static void hex(const uint8_t *b,size_t n,char *s)
{static const char chars[]="0123456789abcdef";for(size_t i=0;i<n;++i){s[i*2]=chars[b[i]>>4];s[i*2+1]=chars[b[i]&15];}s[n*2]=0;}
static int unhex(char c) {return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;}
static bool digest(const char *s,uint8_t b[32])
{if(strlen(s)!=64)return false;for(unsigned i=0;i<32;i++){int a=unhex(s[i*2]),c=unhex(s[i*2+1]);if(a<0||c<0)return false;b[i]=(uint8_t)(a*16+c);}return true;}
static bool relative(const char *s)
{if(!s || !*s || *s=='/' || strlen(s)>=256 || strchr(s,'\\') || strchr(s,':'))return false;
 const char *p=s;while(*p){const char *q=strchr(p,'/');size_t n=q?(size_t)(q-p):strlen(p);if(!n||(n==1&&*p=='.')||(n==2&&!memcmp(p,"..",2)))return false;if(!q)break;p=q+1;if(!*p)return false;}return true;}
static bool index_name(const char *s)
{size_t n=strlen(s);if(n<70 || n>=96 || strncmp(s+64,"-",1) || strcmp(s+n-4,".dji"))return false;
 for(unsigned i=0;i<64;i++)if(unhex(s[i])<0)return false;
 for(size_t i=65;i<n-4;i++)if(s[i]<'0'||s[i]>'9')return false;
 return n>69;}
/* Strict bounded JSON reader for the managed schema. No doubles/rounding or
 * executable paths. Unknown/reordered schema is a cache miss, never trusted. */
typedef struct {const char *p,*end;} json_t;
static bool take(json_t *j,const char *s)
{size_t n=strlen(s);if((size_t)(j->end-j->p)<n||memcmp(j->p,s,n))return false;j->p+=n;return true;}
static bool number(json_t *j,uint64_t *n)
{*n=0;const char *start=j->p;while(j->p<j->end && *j->p>='0' && *j->p<='9'){unsigned d=(unsigned)(*j->p-'0');if(*n>(UINT64_MAX-d)/10)return false;*n=*n*10+d;++j->p;}return j->p>start && (j->p-start==1||*start!='0');}
static bool string(json_t *j,char *out,size_t cap)
{if(!take(j,"\""))return false;size_t n=0;
 while(j->p<j->end && *j->p!='"'){unsigned char c=(unsigned char)*j->p++;if(c=='\\'){if(j->p==j->end)return false;c=(unsigned char)*j->p++;if(c!='"'&&c!='\\')return false;}if(c<32||n+1>=cap)return false;out[n++]=(char)c;}
 if(!take(j,"\""))return false;
 out[n]=0;return true;}
static bool parse(char *text,size_t size,djlink_library_t *l,const djlink_library_ops_t *o)
{json_t j={text,text+size};uint64_t n;
 if(!take(&j,"{\"version\":1,\"generator_version\":1,\"generation\":")||!number(&j,&l->generation)||!l->generation||!take(&j,",\"tracks\":["))return false;
 l->entries=o->allocate(DJLINK_LIBRARY_MAX*sizeof(*l->entries));if(!l->entries)return false;
 while(j.p<j.end && *j.p!=']'){
  if(l->count==DJLINK_LIBRARY_MAX)return false;
  djlink_library_entry_t *e=&l->entries[l->count];memset(e,0,sizeof(*e));char sha[65];
  if(l->count&&!take(&j,","))return false;
  if(!take(&j,"{\"path\":")||!string(&j,e->path,sizeof(e->path))||!relative(e->path)||!take(&j,",\"file_bytes\":")||!number(&j,&n)||!n||n>UINT32_MAX)return false;
  e->file_bytes=(uint32_t)n;
  if(!take(&j,",\"file_crc32\":")||!number(&j,&n)||n>UINT32_MAX)return false;
  e->file_crc32=(uint32_t)n;
  if(!take(&j,",\"mtime\":")||!number(&j,&n)||n>INT64_MAX)return false;
  e->mtime=(int64_t)n;
  if(!take(&j,",\"index_file\":")||!string(&j,e->index_file,sizeof(e->index_file))||!index_name(e->index_file)||!take(&j,",\"index_bytes\":")||!number(&j,&n)||n<72||n>INDEX_CAP)return false;
  e->index_bytes=(uint32_t)n;
  if(!take(&j,",\"index_sha256\":")||!string(&j,sha,sizeof(sha))||!digest(sha,e->index_sha256)||!take(&j,"}"))return false;
  for(size_t i=0;i<l->count;i++)if(!strcmp(l->entries[i].path,e->path))return false;
  ++l->count;
 }
 return take(&j,"]}\n") && j.p==j.end;
}
static bool quoted(FILE *f,const char *s)
{if(fputc('"',f)==EOF)return false;for(;*s;s++){unsigned char c=(unsigned char)*s;if(c<32)return false;if(c=='"'||c=='\\')if(fputc('\\',f)==EOF)return false;if(fputc(c,f)==EOF)return false;}return fputc('"',f)!=EOF;}
static bool finish(FILE *f,bool ok)
{if(ok && fflush(f))ok=false;if(ok && sync_file(f))ok=false;if(fclose(f))ok=false;return ok;}
static bool save_manifest(const char *path,const djlink_library_t *l)
{FILE *f=fopen(path,"wb");if(!f)return false;
 bool ok=fprintf(f,"{\"version\":1,\"generator_version\":1,\"generation\":%llu,\"tracks\":[",(unsigned long long)l->generation)>0;
 for(size_t i=0;i<l->count && ok;i++){
  const djlink_library_entry_t *e=&l->entries[i];char sha[65];hex(e->index_sha256,32,sha);
  ok=(!i||fputc(',',f)!=EOF)&&fputs("{\"path\":",f)>=0&&quoted(f,e->path)&&
   fprintf(f,",\"file_bytes\":%u,\"file_crc32\":%u,\"mtime\":%llu,\"index_file\":",(unsigned)e->file_bytes,(unsigned)e->file_crc32,(unsigned long long)e->mtime)>0&&quoted(f,e->index_file)&&
   fprintf(f,",\"index_bytes\":%u,\"index_sha256\":\"%s\"}",(unsigned)e->index_bytes,sha)>0;
 }
 if(ok)ok=fputs("]}\n",f)>=0;
 long size=ftell(f);if(size<0||(unsigned long)size>DJLINK_LIBRARY_MANIFEST_MAX)ok=false;
 return finish(f,ok);
}
static void *load(const char *path,size_t maximum,size_t *bytes,const djlink_library_ops_t *o)
{*bytes=0;FILE *f=fopen(path,"rb");if(!f)return NULL;struct stat s;
 if(fstat(fileno(f),&s)||s.st_size<=0||(uint64_t)s.st_size>maximum){fclose(f);return NULL;}
 void *data=o->allocate((size_t)s.st_size);if(!data){fclose(f);return NULL;}
 size_t got=fread(data,1,(size_t)s.st_size,f);int closed=fclose(f);
 if(got!=(size_t)s.st_size||closed){o->deallocate(data);return NULL;}*bytes=got;return data;}
static bool join(char *out,size_t cap,const char *root,const char *tail)
{int n=snprintf(out,cap,"%s/%s",root,tail);return n>0&&(size_t)n<cap;}
static const djlink_library_entry_t *find(const djlink_library_t *l,const char *path)
{for(size_t i=0;i<l->count;i++)if(!strcmp(l->entries[i].path,path))return &l->entries[i];return NULL;}
typedef struct {FILE *f;uint32_t size,start,count;uint8_t cache[65536],scratch[1024];const djlink_library_ops_t *ops;size_t track,total;uint64_t done;bool io_failed,cancelled;} reader_t;
static bool read_at(void *context,uint32_t at,void *data,size_t bytes)
{reader_t *r=context;if(at>r->size||bytes>r->size-at)return false;
 if(!r->ops->progress(r->ops->context,2,r->track,r->total,r->done)){r->cancelled=true;return false;}
 if(at<r->start||at-r->start>r->count||bytes>r->count-(at-r->start)){
  r->start=at;r->count=r->size-at;if(r->count>sizeof(r->cache))r->count=sizeof(r->cache);
  if(fseek(r->f,(long)at,SEEK_SET)){r->io_failed=true;return false;}
  size_t got=fread(r->cache,1,r->count,r->f);if(got!=r->count){r->io_failed=true;return false;}r->done+=got;
 }
 if(bytes>r->count-(at-r->start))return false;
 memcpy(data,r->cache+at-r->start,bytes);return true;}
static bool crc_file(reader_t *r,uint32_t *crc)
{*crc=0;uint8_t *data=r->scratch;for(uint32_t at=0;at<r->size;){uint32_t n=r->size-at;if(n>sizeof(r->scratch))n=sizeof(r->scratch);if(!read_at(r,at,data,n))return false;*crc=djlink_mp3_crc32(*crc,data,n);at+=n;}return true;}
static bool valid_index(const char *dir,const djlink_library_entry_t *e,uint8_t *buffer,const djlink_library_ops_t *o)
{char path[512];if(!index_name(e->index_file)||!join(path,sizeof(path),dir,e->index_file))return false;
 FILE *f=fopen(path,"rb");if(!f)return false;struct stat s;bool ok=!fstat(fileno(f),&s)&&s.st_size>=0&&(uint64_t)s.st_size==e->index_bytes&&e->index_bytes<=INDEX_CAP;
 if(ok)ok=fread(buffer,1,e->index_bytes,f)==e->index_bytes;
 if(fclose(f))ok=false;
 uint8_t sha[32];djlink_mp3_index_t index;
 return ok && o->hash(buffer,e->index_bytes,sha) && !memcmp(sha,e->index_sha256,32)&&
  djlink_mp3_index_parse(buffer,e->index_bytes,e->file_bytes,&index)&&index.file_crc==e->file_crc32;
}
static bool collect(const char *dir,const djlink_library_t *l)
{
 DIR *d=opendir(dir);if(!d)return false;bool ok=true;struct dirent *entry;
 while((entry=readdir(d))!=NULL) {
  char name[100];size_t n=strlen(entry->d_name);if(n>=sizeof(name))continue;memcpy(name,entry->d_name,n+1);
  bool temporary=n>4&&!strcmp(name+n-4,".tmp");if(temporary)name[n-4]=0;
  if(!index_name(name))continue;
  bool used=false;for(size_t i=0;i<l->count;i++)if(!strcmp(name,l->entries[i].index_file))used=true;
  if(!temporary&&used)continue;
  char path[640];if(!join(path,sizeof(path),dir,entry->d_name)||remove(path)) {ok=false;break;}
 }
 if(closedir(d))ok=false;
 return ok;
}
/* Kept in caller-selected memory (PSRAM on device), not on gui_loader's stack. */
typedef struct {char dir[512],path[640],temp[640],manifest[640];} prepare_workspace_t;
int djlink_library_prepare(const char *root,size_t count,const djlink_library_ops_t *o,djlink_library_t *result)
{
 if(!root||!o||!result||!o->allocate||!o->deallocate||!o->hash||!o->trust_read||!o->trust_write||!o->writable||!o->track||!o->progress||count>DJLINK_LIBRARY_MAX)return DJLINK_LIBRARY_INVALID;
 djlink_library_free(result,o);
 prepare_workspace_t *workspace=o->allocate(sizeof(*workspace));
 if(!workspace) return DJLINK_LIBRARY_MEMORY;
 int error=DJLINK_LIBRARY_IO;bool rw=false;uint8_t trust[48]={0},old_sha[32]={0};size_t bytes=0;
 djlink_library_t old={0},next={0};
 char *dir=workspace->dir,*path=workspace->path,*temp=workspace->temp,*manifest=workspace->manifest;
 uint8_t *buffer=o->allocate(INDEX_CAP);reader_t *reader=o->allocate(sizeof(*reader));
 if(reader) memset(reader,0,sizeof(*reader));
 if(!buffer||!reader){error=DJLINK_LIBRARY_MEMORY;goto done;}
 if(!join(dir,sizeof(workspace->dir),root,".mosaico/index")||!join(manifest,sizeof(workspace->manifest),dir,"manifest.json"))goto done;
 char *text=load(manifest,DJLINK_LIBRARY_MANIFEST_MAX,&bytes,o);
 if(text){bool hashed=o->hash(text,bytes,old_sha),parsed=parse(text,bytes,&old,o);o->deallocate(text);
  if(!hashed||!parsed){djlink_library_free(&old,o);memset(old_sha,0,32);}}
 bool trusted=o->trust_read(o->context,trust)&&get32(trust)==1&&get32(trust+4)==1&&old.entries&&get64(trust+8)==old.generation&&!memcmp(trust+16,old_sha,32);
 next.entries=o->allocate((count?count:1)*sizeof(*next.entries));if(!next.entries){error=DJLINK_LIBRARY_MEMORY;goto done;}
 memset(next.entries,0,(count?count:1)*sizeof(*next.entries));next.count=count;
 uint64_t generation=old.generation;if(get32(trust)==1 && get64(trust+8)>generation)generation=get64(trust+8);
 if(generation==UINT64_MAX){
  if(!djlink_library_dirty(o)){error=DJLINK_LIBRARY_TRUST;goto done;}
  generation=0;trusted=false;
 }
 next.generation=generation+1;
 for(size_t i=0;i<count;i++){
  if(!o->progress(o->context,1,i,count,0)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
  const char *full=o->track(o->context,i);size_t prefix=strlen(root);
  if(!full||strncmp(full,root,prefix)||full[prefix]!='/'||!relative(full+prefix+1)){error=DJLINK_LIBRARY_INVALID;goto done;}
  djlink_library_entry_t *e=&next.entries[i];strcpy(e->path,full+prefix+1);
  for(size_t j=0;j<i;j++)if(!strcmp(next.entries[j].path,e->path)){error=DJLINK_LIBRARY_INVALID;goto done;}
  struct stat st;if(stat(full,&st)||st.st_size<=0||(uint64_t)st.st_size>UINT32_MAX)goto done;
  e->file_bytes=(uint32_t)st.st_size;e->mtime=st.st_mtime<0?0:st.st_mtime;
  const djlink_library_entry_t *cached=find(&old,e->path);bool reusable=cached&&cached->file_bytes==e->file_bytes&&valid_index(dir,cached,buffer,o);
  if(trusted&&reusable){*e=*cached;continue;}
  memset(reader,0,sizeof(*reader));reader->f=fopen(full,"rb");if(!reader->f)goto done;
  reader->size=e->file_bytes;reader->ops=o;reader->track=i;reader->total=count;
  bool ok=true;
  if(reusable)ok=crc_file(reader,&e->file_crc32);
  if(ok&&reusable&&e->file_crc32==cached->file_crc32){*e=*cached;if(fclose(reader->f)){reader->f=NULL;goto done;}reader->f=NULL;continue;}
  size_t built=0;if(ok)ok=djlink_mp3_index_build_with_scratch(read_at,reader,e->file_bytes,buffer,INDEX_CAP,&built,reader->scratch,sizeof(reader->scratch));
  if(fclose(reader->f))ok=false;
  reader->f=NULL;
  if(!ok){error=reader->cancelled?DJLINK_LIBRARY_CANCELLED:reader->io_failed?DJLINK_LIBRARY_IO:DJLINK_LIBRARY_FORMAT;goto done;}
  e->index_bytes=(uint32_t)built;e->file_crc32=get32(buffer+20);
  uint8_t sha[32];char name[65];if(!o->hash(e->path,strlen(e->path),sha)||!o->hash(buffer,built,e->index_sha256))goto done;hex(sha,32,name);
  snprintf(e->index_file,sizeof(e->index_file),"%s-%llu.dji",name,(unsigned long long)next.generation);
  if(!rw){if(!djlink_library_dirty(o)){error=DJLINK_LIBRARY_TRUST;goto done;}if(!o->writable(o->context,true))goto done;rw=true;
   if(!join(path,sizeof(workspace->path),root,".mosaico")||(mkdir_mode(path)&&errno!=EEXIST)||(mkdir_mode(dir)&&errno!=EEXIST))goto done;}
  if(!join(path,sizeof(workspace->path),dir,e->index_file)||snprintf(temp,sizeof(workspace->temp),"%s.tmp",path)>=(int)sizeof(workspace->temp))goto done;
  if(!o->progress(o->context,3,i,count,reader->done)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
  FILE *f=fopen(temp,"wb");if(!f)goto done;
  if(!finish(f,fwrite(buffer,1,built,f)==built))goto done;
  if(!o->progress(o->context,3,i,count,reader->done)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
  /* A previous interrupted generation may have left this unreferenced name. */
  if(remove(path)&&errno!=ENOENT)goto done;
  if(rename(temp,path)||!valid_index(dir,e,buffer,o))goto done;
 }
 /* CLEAN unchanged boot performs no writes. */
 if(trusted&&old.count==count){bool same=true;for(size_t i=0;i<count;i++){const djlink_library_entry_t *e=find(&old,next.entries[i].path);if(!e||strcmp(e->index_file,next.entries[i].index_file))same=false;}
  if(same&&!rw){next.generation=old.generation;next.ready=true;*result=next;memset(&next,0,sizeof(next));error=0;goto done;}}
 if(!rw){if(!djlink_library_dirty(o)){error=DJLINK_LIBRARY_TRUST;goto done;}if(!o->writable(o->context,true))goto done;rw=true;
  if(!join(path,sizeof(workspace->path),root,".mosaico")||(mkdir_mode(path)&&errno!=EEXIST)||(mkdir_mode(dir)&&errno!=EEXIST))goto done;}
 if(!o->progress(o->context,3,count,count,0)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
 if(snprintf(temp,sizeof(workspace->temp),"%s.tmp",manifest)>=(int)sizeof(workspace->temp)||!save_manifest(temp,&next))goto done;
 if(!o->progress(o->context,3,count,count,0)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
 text=load(temp,DJLINK_LIBRARY_MANIFEST_MAX,&bytes,o);djlink_library_t verify={0};
 bool checked=text&&parse(text,bytes,&verify,o)&&verify.count==next.count&&verify.generation==next.generation;
 djlink_library_free(&verify,o);o->deallocate(text);if(!checked)goto done;
 if(!o->progress(o->context,3,count,count,0)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
 /* Replacement need not be atomic: DIRTY remains durable through recovery. */
 if(remove(manifest)&&errno!=ENOENT)goto done;
 if(rename(temp,manifest))goto done;
 if(!o->progress(o->context,3,count,count,0)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
 if(!collect(dir,&next))goto done;
 if(!o->writable(o->context,false))goto done;
 rw=false;
 if(!o->progress(o->context,3,count,count,0)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
 text=load(manifest,DJLINK_LIBRARY_MANIFEST_MAX,&bytes,o);
 checked=text&&parse(text,bytes,&verify,o)&&verify.count==next.count&&verify.generation==next.generation&&o->hash(text,bytes,old_sha);
 o->deallocate(text);djlink_library_free(&verify,o);if(!checked)goto done;
 for(size_t i=0;i<count;i++)if(!valid_index(dir,&next.entries[i],buffer,o))goto done;
 if(!o->progress(o->context,3,count,count,0)){error=DJLINK_LIBRARY_CANCELLED;goto done;}
 memset(trust,0,48);put32(trust,1);put32(trust+4,1);put64(trust+8,next.generation);memcpy(trust+16,old_sha,32);
 if(!o->trust_write(o->context,trust)){error=DJLINK_LIBRARY_TRUST;goto done;}
 next.ready=true;*result=next;memset(&next,0,sizeof(next));error=0;
 done:
 if(reader&&reader->f)fclose(reader->f);
 if(rw&&!o->writable(o->context,false))error=DJLINK_LIBRARY_IO;
 djlink_library_free(&old,o);djlink_library_free(&next,o);o->deallocate(reader);o->deallocate(buffer);o->deallocate(workspace);return error;
}

static const djlink_library_entry_t *binding(const char *root,const char *path,const djlink_library_t *l)
{
 if(!root||!path||!l||!l->ready||!l->generation)return NULL;
 size_t n=strlen(root);
 if(strncmp(root,path,n)||path[n]!='/'||!relative(path+n+1))return NULL;
 return find(l,path+n+1);
}
int djlink_library_validate(const char *root,const char *path,uint32_t file_bytes,
 const djlink_library_token_t *token,const djlink_library_t *l,const djlink_library_ops_t *o)
{
 if(!token||!o||!o->hash||!l||token->generation!=l->generation)return DJLINK_LIBRARY_INVALID;
 const djlink_library_entry_t *e=binding(root,path,l);uint8_t sha[32];
 if(!e||!o->hash(e->path,strlen(e->path),sha)||memcmp(sha,token->path_sha256,32)||
    memcmp(e->index_sha256,token->index_sha256,32)||token->file_bytes!=e->file_bytes)return DJLINK_LIBRARY_INVALID;
 return e->file_bytes==file_bytes?DJLINK_LIBRARY_OK:DJLINK_LIBRARY_FORMAT;
}
int djlink_library_read_index(const char *root,const char *path,uint32_t file_bytes,
 const djlink_library_t *l,const djlink_library_ops_t *o,void **data,size_t *bytes,djlink_library_token_t *token)
{
 if(data)*data=NULL;
 if(bytes)*bytes=0;
 if(token)memset(token,0,sizeof(*token));
 if(!data||!bytes||!token||!o||!o->allocate||!o->deallocate||!o->hash)return DJLINK_LIBRARY_INVALID;
 const djlink_library_entry_t *e=binding(root,path,l);
 if(!e)return DJLINK_LIBRARY_INVALID;
 if(e->file_bytes!=file_bytes||!index_name(e->index_file)||e->index_bytes<72||e->index_bytes>INDEX_CAP)return DJLINK_LIBRARY_FORMAT;
 char filename[512];int n=snprintf(filename,sizeof(filename),"%s/.mosaico/index/%s",root,e->index_file);
 if(n<0||(size_t)n>=sizeof(filename))return DJLINK_LIBRARY_INVALID;
 FILE *f=fopen(filename,"rb");if(!f)return DJLINK_LIBRARY_IO;
 struct stat st;
 if(fstat(fileno(f),&st)||st.st_size<0||(uint64_t)st.st_size!=e->index_bytes){fclose(f);return DJLINK_LIBRARY_FORMAT;}
 uint8_t *buffer=o->allocate(e->index_bytes);
 if(!buffer){fclose(f);return DJLINK_LIBRARY_MEMORY;}
 bool read_ok=fread(buffer,1,e->index_bytes,f)==e->index_bytes;
 if(fclose(f))read_ok=false;
 if(!read_ok){o->deallocate(buffer);return DJLINK_LIBRARY_IO;}
 uint8_t sha[32];djlink_mp3_index_t view;
 if(!o->hash(buffer,e->index_bytes,sha)||memcmp(sha,e->index_sha256,32)||
    !djlink_mp3_index_parse(buffer,e->index_bytes,file_bytes,&view)||view.file_crc!=e->file_crc32){o->deallocate(buffer);return DJLINK_LIBRARY_FORMAT;}
 djlink_library_token_t checked={.generation=l->generation,.file_bytes=file_bytes};
 if(!o->hash(e->path,strlen(e->path),checked.path_sha256)){o->deallocate(buffer);return DJLINK_LIBRARY_IO;}
 memcpy(checked.index_sha256,sha,32);*token=checked;*data=buffer;*bytes=e->index_bytes;return DJLINK_LIBRARY_OK;
}
