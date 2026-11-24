/* Typed Win64 adapters for d3dx9_42.dll vector/plane/matrix helpers.
 * Row-vector, row-major D3DX conventions (out = v * M, matrix element
 * (r,c) at byte offset (r*4+c)*4). Output may alias input: every thunk
 * computes into a temporary before touching guest memory, matching the
 * documented aliasing guarantee.
 *
 * Explicit profile, anything else is an SE_TARGET stop (never faked):
 *  - MXCSR exception-masked, round-to-nearest, DAZ/FTZ clear; the low
 *    status bits are left untouched (finite inputs raise nothing).
 *  - Every input and every output float is zero or a finite normal;
 *    NaN/infinite/subnormal operands and subnormal/overflowing results
 *    stop (real SSE would raise MXCSR flags we do not model).
 *  - NULL argument pointers stop; unaligned guest pointers are allowed
 *    (scalar movss loads/stores are unaligned-tolerant).
 * D3DXMatrixInverse returns NULL for a singular matrix (determinant
 * exactly zero in single precision) and writes *pDeterminant when it is
 * non-NULL; D3DXPlaneNormalize returns NULL for a zero normal;
 * D3DXVec3Normalize of a zero vector returns the zero vector (all three
 * are the documented D3DX behaviour). Arithmetic is IEEE single precision
 * in the documented formula order, no FMA. round21:se64-glm-d3dx
 */
#ifndef SE64_D3DX9_42_64_H
#define SE64_D3DX9_42_64_H
#include "runtime.h"
#include "abi.h"
#include "crt.h"
#include <math.h>
#include <string.h>

static inline int se_d3dx_state_ok(const SeCpu *c){
    uint32_t m=c->mxcsr;
    return (m&UINT32_C(0x1f80))==UINT32_C(0x1f80)&&(m&UINT32_C(0x6000))==0&&
           (m&UINT32_C(0x8040))==0;
}
static inline int se_d3dx_value_ok(uint32_t bits){
    uint32_t mag=bits&UINT32_C(0x7fffffff);
    return mag==0||(mag>=UINT32_C(0x00800000)&&mag<=UINT32_C(0x7f7fffff));
}
static inline float se_d3dx_from_bits(uint32_t b){float f;memcpy(&f,&b,4);return f;}
static inline uint32_t se_d3dx_to_bits(float f){uint32_t b;memcpy(&b,&f,4);return b;}

/* Read n floats (validated) / write n floats (validated) from guest memory. */
static inline int se_d3dx_read(SeCpu*c,uint64_t addr,uint32_t*bits,unsigned n){
    for(unsigned i=0;i<n;++i){
        bits[i]=(uint32_t)se_load(c,addr+4ull*i,4);
        if(c->error)return c->error;
        if(!se_d3dx_value_ok(bits[i]))return c->error=SE_TARGET;
    }
    return SE_OK;
}
static inline int se_d3dx_write(SeCpu*c,uint64_t addr,const uint32_t*bits,unsigned n){
    for(unsigned i=0;i<n;++i){
        if(!se_d3dx_value_ok(bits[i]))return c->error=SE_TARGET;
        se_store(c,addr+4ull*i,bits[i],4);
        if(c->error)return c->error;
    }
    return SE_OK;
}
static inline void se_d3dx_load(const uint32_t*bits,float*out,unsigned n){
    for(unsigned i=0;i<n;++i)out[i]=se_d3dx_from_bits(bits[i]);
}

/* D3DXVECTOR3* D3DXVec3TransformCoord(D3DXVECTOR3*,const D3DXVECTOR3*,
 *                                     const D3DXMATRIX*)  -- implicit w = 1. */
static inline int se_d3dx_vec3_transform_coord_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),v=se_winarg(c,1),m=se_winarg(c,2);
    if(c->error)return c->error;
    if(!o||!v||!m)return c->error=SE_TARGET;
    uint32_t vb[3],mb[16],rb[3];
    if(se_d3dx_read(c,v,vb,3)||se_d3dx_read(c,m,mb,16))return c->error;
    float fv[3],fm[16],r[3];
    se_d3dx_load(vb,fv,3);se_d3dx_load(mb,fm,16);
    r[0]=fv[0]*fm[0]+fv[1]*fm[4]+fv[2]*fm[8]+fm[12];
    r[1]=fv[0]*fm[1]+fv[1]*fm[5]+fv[2]*fm[9]+fm[13];
    r[2]=fv[0]*fm[2]+fv[1]*fm[6]+fv[2]*fm[10]+fm[14];
    for(unsigned i=0;i<3;++i)rb[i]=se_d3dx_to_bits(r[i]);
    if(se_d3dx_write(c,o,rb,3))return c->error;
    return se_crt_return(c,o);
}

/* D3DXVECTOR3* D3DXVec3TransformNormal(D3DXVECTOR3*,const D3DXVECTOR3*,
 *                                     const D3DXMATRIX*)  -- translation row ignored. */
static inline int se_d3dx_vec3_transform_normal_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),v=se_winarg(c,1),m=se_winarg(c,2);
    if(c->error)return c->error;
    if(!o||!v||!m)return c->error=SE_TARGET;
    uint32_t vb[3],mb[16],rb[3];
    if(se_d3dx_read(c,v,vb,3)||se_d3dx_read(c,m,mb,16))return c->error;
    float fv[3],fm[16],r[3];
    se_d3dx_load(vb,fv,3);se_d3dx_load(mb,fm,16);
    r[0]=fv[0]*fm[0]+fv[1]*fm[4]+fv[2]*fm[8];
    r[1]=fv[0]*fm[1]+fv[1]*fm[5]+fv[2]*fm[9];
    r[2]=fv[0]*fm[2]+fv[1]*fm[6]+fv[2]*fm[10];
    for(unsigned i=0;i<3;++i)rb[i]=se_d3dx_to_bits(r[i]);
    if(se_d3dx_write(c,o,rb,3))return c->error;
    return se_crt_return(c,o);
}

/* D3DXVECTOR3* D3DXVec3Normalize(D3DXVECTOR3*,const D3DXVECTOR3*);
 * a zero-length input yields the zero vector (documented D3DX behaviour). */
static inline int se_d3dx_vec3_normalize_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),v=se_winarg(c,1);
    if(c->error)return c->error;
    if(!o||!v)return c->error=SE_TARGET;
    uint32_t vb[3],rb[3];
    if(se_d3dx_read(c,v,vb,3))return c->error;
    float fv[3],r[3];
    se_d3dx_load(vb,fv,3);
    float len=sqrtf(fv[0]*fv[0]+fv[1]*fv[1]+fv[2]*fv[2]);
    if(len==0.0f){r[0]=r[1]=r[2]=0.0f;}
    else{r[0]=fv[0]/len;r[1]=fv[1]/len;r[2]=fv[2]/len;}
    for(unsigned i=0;i<3;++i)rb[i]=se_d3dx_to_bits(r[i]);
    if(se_d3dx_write(c,o,rb,3))return c->error;
    return se_crt_return(c,o);
}

/* D3DXPLANE* D3DXPlaneNormalize(D3DXPLANE*,const D3DXPLANE*);
 * a zero normal yields NULL (documented D3DX behaviour, output untouched). */
static inline int se_d3dx_plane_normalize_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),p=se_winarg(c,1);
    if(c->error)return c->error;
    if(!o||!p)return c->error=SE_TARGET;
    uint32_t pb[4],rb[4];
    if(se_d3dx_read(c,p,pb,4))return c->error;
    float fp[4],r[4];
    se_d3dx_load(pb,fp,4);
    float norm=sqrtf(fp[0]*fp[0]+fp[1]*fp[1]+fp[2]*fp[2]);
    if(norm==0.0f)return se_crt_return(c,0);
    r[0]=fp[0]/norm;r[1]=fp[1]/norm;r[2]=fp[2]/norm;r[3]=fp[3]/norm;
    for(unsigned i=0;i<4;++i)rb[i]=se_d3dx_to_bits(r[i]);
    if(se_d3dx_write(c,o,rb,4))return c->error;
    return se_crt_return(c,o);
}

/* D3DXPLANE* D3DXPlaneTransform(D3DXPLANE*,const D3DXPLANE*,const D3DXMATRIX*);
 * plane row vector times the matrix (docs: pM is the inverse transpose of
 * the point transformation). */
static inline int se_d3dx_plane_transform_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),p=se_winarg(c,1),m=se_winarg(c,2);
    if(c->error)return c->error;
    if(!o||!p||!m)return c->error=SE_TARGET;
    uint32_t pb[4],mb[16],rb[4];
    if(se_d3dx_read(c,p,pb,4)||se_d3dx_read(c,m,mb,16))return c->error;
    float fp[4],fm[16],r[4];
    se_d3dx_load(pb,fp,4);se_d3dx_load(mb,fm,16);
    for(unsigned row=0;row<4;++row)
        r[row]=fp[0]*fm[row*4+0]+fp[1]*fm[row*4+1]+fp[2]*fm[row*4+2]+fp[3]*fm[row*4+3];
    for(unsigned i=0;i<4;++i)rb[i]=se_d3dx_to_bits(r[i]);
    if(se_d3dx_write(c,o,rb,4))return c->error;
    return se_crt_return(c,o);
}

/* D3DXMATRIX* D3DXMatrixMultiply(D3DXMATRIX*,const D3DXMATRIX*,const D3DXMATRIX*);
 * pOut = pM1 * pM2 in row-vector convention (pM1 transformation first). */
static inline int se_d3dx_matrix_multiply_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),a=se_winarg(c,1),b=se_winarg(c,2);
    if(c->error)return c->error;
    if(!o||!a||!b)return c->error=SE_TARGET;
    uint32_t ab[16],bb[16],rb[16];
    if(se_d3dx_read(c,a,ab,16)||se_d3dx_read(c,b,bb,16))return c->error;
    float fa[16],fb[16],r[16];
    se_d3dx_load(ab,fa,16);se_d3dx_load(bb,fb,16);
    for(unsigned row=0;row<4;++row)
        for(unsigned col=0;col<4;++col){
            unsigned k=row*4+col;
            r[k]=fa[row*4+0]*fb[0*4+col]+fa[row*4+1]*fb[1*4+col]+
                 fa[row*4+2]*fb[2*4+col]+fa[row*4+3]*fb[3*4+col];
        }
    for(unsigned i=0;i<16;++i)rb[i]=se_d3dx_to_bits(r[i]);
    if(se_d3dx_write(c,o,rb,16))return c->error;
    return se_crt_return(c,o);
}

/* D3DXMATRIX* D3DXMatrixMultiplyTranspose(D3DXMATRIX*,const D3DXMATRIX*,
 *                                         const D3DXMATRIX*); transpose(pM1*pM2). */
static inline int se_d3dx_matrix_multiply_transpose_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),a=se_winarg(c,1),b=se_winarg(c,2);
    if(c->error)return c->error;
    if(!o||!a||!b)return c->error=SE_TARGET;
    uint32_t ab[16],bb[16],rb[16];
    if(se_d3dx_read(c,a,ab,16)||se_d3dx_read(c,b,bb,16))return c->error;
    float fa[16],fb[16],r[16];
    se_d3dx_load(ab,fa,16);se_d3dx_load(bb,fb,16);
    for(unsigned row=0;row<4;++row)
        for(unsigned col=0;col<4;++col){
            /* transposed product element (row,col) = product element (col,row) */
            r[row*4+col]=fa[col*4+0]*fb[0*4+row]+fa[col*4+1]*fb[1*4+row]+
                         fa[col*4+2]*fb[2*4+row]+fa[col*4+3]*fb[3*4+row];
        }
    for(unsigned i=0;i<16;++i)rb[i]=se_d3dx_to_bits(r[i]);
    if(se_d3dx_write(c,o,rb,16))return c->error;
    return se_crt_return(c,o);
}

/* D3DXMATRIX* D3DXMatrixTranspose(D3DXMATRIX*,const D3DXMATRIX*); exact. */
static inline int se_d3dx_matrix_transpose_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),m=se_winarg(c,1);
    if(c->error)return c->error;
    if(!o||!m)return c->error=SE_TARGET;
    uint32_t mb[16],rb[16];
    if(se_d3dx_read(c,m,mb,16))return c->error;
    for(unsigned row=0;row<4;++row)
        for(unsigned col=0;col<4;++col)rb[row*4+col]=mb[col*4+row];
    if(se_d3dx_write(c,o,rb,16))return c->error;
    return se_crt_return(c,o);
}

/* 3x3 minor of row-major m: rows r0,r1,r2 and columns c0,c1,c2. */
static inline float se_d3dx_minor(const float*m,unsigned r0,unsigned r1,unsigned r2,
                                  unsigned c0,unsigned c1,unsigned c2){
    return m[r0*4+c0]*(m[r1*4+c1]*m[r2*4+c2]-m[r2*4+c1]*m[r1*4+c2])
          -m[r0*4+c1]*(m[r1*4+c0]*m[r2*4+c2]-m[r2*4+c0]*m[r1*4+c2])
          +m[r0*4+c2]*(m[r1*4+c0]*m[r2*4+c1]-m[r2*4+c0]*m[r1*4+c1]);
}
/* D3DXMATRIX* D3DXMatrixInverse(D3DXMATRIX*,FLOAT*,const D3DXMATRIX*);
 * NULL (after storing the determinant) when the matrix is singular. */
static inline int se_d3dx_matrix_inverse_import64(SeCpu*c){
    if(c->error)return c->error;
    if(!se_d3dx_state_ok(c))return c->error=SE_TARGET;
    uint64_t o=se_winarg(c,0),d=se_winarg(c,1),m=se_winarg(c,2);
    if(c->error)return c->error;
    if(!o||!m)return c->error=SE_TARGET;
    uint32_t mb[16],rb[16];
    if(se_d3dx_read(c,m,mb,16))return c->error;
    float fm[16];
    se_d3dx_load(mb,fm,16);
    /* cofactor expansion along column 0 of the row-major matrix */
    float det= fm[0*4+0]*se_d3dx_minor(fm,1,2,3,1,2,3)
              -fm[1*4+0]*se_d3dx_minor(fm,0,2,3,1,2,3)
              +fm[2*4+0]*se_d3dx_minor(fm,0,1,3,1,2,3)
              -fm[3*4+0]*se_d3dx_minor(fm,0,1,2,1,2,3);
    uint32_t det_bits=se_d3dx_to_bits(det);
    if(d){ /* documented: *pDeterminant receives the value even when singular */
        if(!se_d3dx_value_ok(det_bits))return c->error=SE_TARGET;
        se_store(c,d,det_bits,4);
        if(c->error)return c->error;
    }
    if(det==0.0f)return se_crt_return(c,0);
    float inv[16];
    for(unsigned row=0;row<4;++row)
        for(unsigned col=0;col<4;++col){
            /* remove row `col`, column `row` for the transposed cofactor */
            unsigned keep[3];unsigned n=0;
            for(unsigned i=0;i<4;++i)if(i!=col)keep[n++]=i;
            float minor;
            unsigned r0=keep[0],r1=keep[1],r2=keep[2],kc[3];unsigned kn=0;
            for(unsigned j=0;j<4;++j)if(j!=row)kc[kn++]=j;
            minor=se_d3dx_minor(fm,r0,r1,r2,kc[0],kc[1],kc[2]);
            if((row+col)&1)minor=-minor;
            inv[row*4+col]=minor/det;
        }
    for(unsigned i=0;i<16;++i)rb[i]=se_d3dx_to_bits(inv[i]);
    if(se_d3dx_write(c,o,rb,16))return c->error;
    return se_crt_return(c,o);
}
#endif
