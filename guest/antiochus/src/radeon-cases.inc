/* SPDX-License-Identifier: GPL-2.0-or-later
 * Original fixed-function probes. ATI's demo catalog supplies the topics only. */
static void radeon_quad(int x, int y, int w, int h, float s1, float t1, float z) {
    STEP({
        glBegin(GL_QUADS);
        glTexCoord3f(0,0,z); glVertex2i(x,y);
        glTexCoord3f(s1,0,z); glVertex2i(x+w,y);
        glTexCoord3f(s1,t1,z); glVertex2i(x+w,y+h);
        glTexCoord3f(0,t1,z); glVertex2i(x,y+h);
        glEnd();
    });
}

static int radeon_dot3(const char *extensions, int sw, int core13) {
    static const GLubyte normals[4][4]={{0,128,128,255},{159,128,128,255},
                                        {191,128,128,255},{255,128,128,255}};
    static const GLubyte tint[4]={76,156,224,255};
    GLint units=0;
    int i;
    if(!core13 && !(ext(extensions,"GL_ARB_multitexture") && ext(extensions,"GL_ARB_texture_env_dot3") &&
                    ext(extensions,"GL_ARB_texture_env_combine"))) {
        if(!sw) return reason("Two-stage ARB combine / DOT3 unavailable",UNSUPPORTED);
        ant_text("reference_method","Analytic DOT3 and modulation, Apple draws the tiles");
        for(i=0;i<4;++i) {
            float dot=2.f*(normals[i][0]/255.f-.5f)+2.f/(255.f*255.f);
            if(dot<0) dot=0;
            if(dot>1) dot=1;
            STEP(glColor4f(tint[0]*dot/255,tint[1]*dot/255,tint[2]*dot/255,1));
            rect((i%2)*16,(i/2)*16,16,16);
        }
        return OK;
    }
    STEP(glGetIntegerv(GL_MAX_TEXTURE_UNITS,&units)); ant_number("texture_units",units);
    if(units<2) return reason("Two fixed-function texture units required",UNSUPPORTED);
    texture(); STEP(glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,normals));
    STEP(glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_COMBINE));
    STEP(glTexEnvi(GL_TEXTURE_ENV,GL_COMBINE_RGB,GL_DOT3_RGB));
    STEP(glTexEnvi(GL_TEXTURE_ENV,GL_SOURCE0_RGB,GL_TEXTURE));
    STEP(glTexEnvi(GL_TEXTURE_ENV,GL_SOURCE1_RGB,GL_PRIMARY_COLOR));
    STEP(glEnable(GL_TEXTURE_2D)); STEP(glColor4ub(255,128,128,255));
    STEP(glActiveTexture(GL_TEXTURE1)); texture();
    STEP(glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,tint));
    STEP(glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_MODULATE));
    STEP(glEnable(GL_TEXTURE_2D)); STEP(glActiveTexture(GL_TEXTURE0));
    radeon_quad(0,0,W,H,1,1,0);
    return OK;
}

static int radeon_dot3_single(const char *extensions, int sw, int core13, GLenum mode) {
    static const GLubyte texel[]={192,64,224,255};
    static const GLfloat diffuse[][4]={{.75f,.625f,.75f,.25f},{0,1,0,.25f},{1,0,1,.25f}};
    static const GLubyte dot[]={129,0,255};
    static const int edge[]={0,10,22,32};
    int i,native=core13 || (ext(extensions,"GL_ARB_texture_env_dot3") &&
                              ext(extensions,"GL_ARB_texture_env_combine"));
    ant_text("dot3_operation",mode==GL_DOT3_RGBA?"DOT3_RGBA":"DOT3_RGB");
    ant_text("dot3_inputs","unit 0; RGBA8 texel 192 64 224 255; diffuse (.75,.625,.75,.25) (0,1,0,.25) (1,0,1,.25)");
    ant_text("dot3_expected_rgb","129 0 255");
    ant_text("dot3_expected_alpha",mode==GL_DOT3_RGBA?"129 0 255":"64 64 64");
    if(!native && !sw) return reason("Single-stage ARB combine / DOT3 unavailable",UNSUPPORTED);
    if(native) {
        texture();
        STEP(glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,texel));
        STEP(glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_COMBINE));
        STEP(glTexEnvi(GL_TEXTURE_ENV,GL_COMBINE_RGB,mode));
        STEP(glTexEnvi(GL_TEXTURE_ENV,GL_SOURCE0_RGB,GL_TEXTURE));
        STEP(glTexEnvi(GL_TEXTURE_ENV,GL_SOURCE1_RGB,GL_PRIMARY_COLOR));
        STEP(glTexEnvi(GL_TEXTURE_ENV,GL_COMBINE_ALPHA,GL_REPLACE));
        STEP(glTexEnvi(GL_TEXTURE_ENV,GL_SOURCE0_ALPHA,GL_PRIMARY_COLOR));
        STEP(glEnable(GL_TEXTURE_2D));
    } else ant_text("reference_method","Analytic DOT3 bands, Apple draws the tiles");
    for(i=0;i<3;++i) {
        if(native) { STEP(glColor4fv(diffuse[i])); }
        else { STEP(glColor4ub(dot[i],dot[i],dot[i],mode==GL_DOT3_RGBA?dot[i]:64)); }
        rect(edge[i],0,edge[i+1]-edge[i],H);
    }
    return OK;
}


static int radeon_cube(const char *extensions, int sw, int core13) {
    static const GLubyte shade[6][3]={{200,40,20},{36,196,44},{44,52,216},
                                        {224,176,32},{180,40,172},{28,192,188}};
    /* Cubemap axes and face-local positive S (OpenGL cube selection table). */
    static const int axis[6][3]={{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    static const int right[6][3]={{0,0,-1},{0,0,1},{1,0,0},{1,0,0},{1,0,0},{-1,0,0}};
    int native=core13 || ext(extensions,"GL_ARB_texture_cube_map"),face,i,k,tile,band;
    if(!native && !sw) return reason("Cube maps unavailable",UNSUPPORTED);
    if(native) {
        STEP(glEnable(GL_TEXTURE_CUBE_MAP));
        STEP(glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MIN_FILTER,GL_NEAREST));
        STEP(glTexParameteri(GL_TEXTURE_CUBE_MAP,GL_TEXTURE_MAG_FILTER,GL_NEAREST));
        STEP(glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE));
        for(face=0;face<6;++face) {
            GLubyte tex[4][4];
            for(i=0;i<4;++i) {
                for(k=0;k<3;++k) tex[i][k]=shade[face][k]/((i&1)?1:2);
                tex[i][3]=255;
            }
            STEP(glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+face,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,tex));
        }
    } else ant_text("reference_method","Analytic directional bands, Apple draws the tiles");
    for(tile=0;tile<8;++tile) for(band=0;band<2;++band) {
        GLfloat dir[3];
        face=tile%6;
        if(native) {
            for(k=0;k<3;++k) dir[k]=axis[face][k]+(band?.5f:-.5f)*right[face][k];
            STEP(glTexCoord3fv(dir));
        } else {
            STEP(glColor3ub(shade[face][0]/(band?1:2),shade[face][1]/(band?1:2),shade[face][2]/(band?1:2)));
        }
        rect((tile%4)*8+band*4,(tile/4)*16,4,16);
    }
    return OK;
}

static void radeon_volume(int mip) {
    GLubyte data[8*8*4*4];
    int level,n,depth,z,i,x,y;
    STEP(glEnable(GL_TEXTURE_3D));
    STEP(glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE));
    STEP(glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MAG_FILTER,GL_NEAREST));
    STEP(glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MIN_FILTER,mip?GL_NEAREST_MIPMAP_NEAREST:GL_NEAREST));
    for(level=0,n=8,depth=4;n;level++,n/=2,depth=depth>1?depth/2:1) {
        for(z=0;z<depth;++z) for(i=0;i<n*n;++i) {
            GLubyte *p=data+4*(z*n*n+i);
            p[0]=28+level*64; p[1]=32+z*60; p[2]=224-level*32-z*16; p[3]=255;
        }
        STEP(glTexImage3D(GL_TEXTURE_3D,level,GL_RGBA8,n,n,depth,0,GL_RGBA,GL_UNSIGNED_BYTE,data));
        if(!mip) break;
    }
    for(y=0;y<2;++y) for(x=0;x<4;++x) {
        int slice=y?3-x:x;
        level=mip?x:0;
        /* Exactly 2^level base texels per pixel, halfway between LOD selection boundaries. */
        radeon_quad(8*x,16*y,8,16,1<<level,1,(slice+.5f)/4.f);
    }
}

static int radeon_aniso(const char *extensions, int sw) {
    int supported=ext(extensions,"GL_EXT_texture_filter_anisotropic"), tile,n,level,x,y,side;
    GLfloat maximum=0,stored=0;
    GLubyte data[32*32*4];
    if(!supported && !sw) return reason("GL_EXT_texture_filter_anisotropic unavailable",UNSUPPORTED);
    if(supported) {
        STEP(glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT,&maximum));
        ant_number("max_anisotropy",maximum);
        if(maximum<2) return reason("Advertised anisotropy limit below 2",FAIL);
    } else ant_text("reference_method","Isotropic Apple renderer; green is a quality diagnostic");
    STEP(glEnable(GL_TEXTURE_2D)); STEP(glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE));
    STEP(glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR));
    STEP(glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR));
    for(tile=0;tile<2;++tile) {
        for(n=32,level=0;n;n/=2,++level) {
            for(y=0;y<n;++y) for(x=0;x<n;++x) {
                GLubyte *p=data+4*(y*n+x);
                /* The bottom tile is uniform. The top tile has directional stripes in green. */
                p[0]=tile?188:32; p[2]=tile?44:216; p[3]=255;
                p[1]=!tile?96:n<8?128:((y/(n/8))&1)?224:32;
            }
            STEP(glTexImage2D(GL_TEXTURE_2D,level,GL_RGBA8,n,n,0,GL_RGBA,GL_UNSIGNED_BYTE,data));
        }
        for(side=0;side<2;++side) {
            if(supported) {
                STEP(glTexParameterf(GL_TEXTURE_2D,GL_TEXTURE_MAX_ANISOTROPY_EXT,side?2.f:1.f));
                STEP(glGetTexParameterfv(GL_TEXTURE_2D,GL_TEXTURE_MAX_ANISOTROPY_EXT,&stored));
                ant_number("anisotropy_state",stored);
                if(stored!=(side?2.f:1.f)) return reason("Anisotropy parameter readback mismatch",FAIL);
            }
            radeon_quad(side*16,tile*16,16,16,4,1,0);
        }
    }
    return OK;
}

static int radeon_pn(const char *extensions,int sw) {
    static const float probe_y[4]={4,8.75f,14,30};
    /* For A=(4,10), B=(28,10), N=(-/+sqrt(.5),-sqrt(.5),0), the
       cubic boundary at x=16 has y=7. Flat shading would leave y=8.75 empty. */
    static const GLfloat white[4]={1,1,1,1};
    int i;
    if(sw) {
        ant_text("reference_method","Apple fills probes at the analytic PN silhouette");
        STEP(glColor4ub(255,255,255,255)); rect(8,0,16,32);
        return OK;
    }
    int atix=ext(extensions,"GL_ATIX_pn_triangles");
    if(!atix && !ext(extensions,"GL_ATI_pn_triangles"))
        return reason("Neither ATIX nor ATI PN triangles advertised",UNSUPPORTED);
    const char *symbol=atix?"glPNTrianglesiATIX":"glPNTrianglesiATI";
    void (*param)(GLenum,GLint)=(void (*)(GLenum,GLint))dlsym(RTLD_DEFAULT,symbol);
    ant_text("pn_entry",symbol);
    if(!param) return reason("Advertised PN entry point missing",FAIL);
    /* The Tiger OpenGL SDK assigns 0x6090 to both spellings; the later ARB
       registry ATI range starts at 0x87f0. Query the alternative only for ATI. */
    GLenum base=0x6090;
    GLint maximum=0;
    ant_text("step","Query PN token range");
    glGetIntegerv(base+1,&maximum);
    GLenum error=glGetError();
    ant_number("pn_apple_token_error",error);
    if(!atix && error==GL_INVALID_ENUM) {
        base=0x87f0; STEP(glGetIntegerv(base+1,&maximum));
    } else if(error!=GL_NO_ERROR) return reason("Advertised PN token range unavailable",FAIL);
    ant_number("pn_token_base",base); ant_number("pn_max_level",maximum);
    if(maximum<2) return reason("PN level 2 unavailable",UNSUPPORTED);
    STEP(param(base+2,base+6)); STEP(param(base+3,base+7)); STEP(param(base+4,2));
    STEP(glEnable(base)); STEP(glEnable(GL_LIGHTING));
    STEP(glMaterialfv(GL_FRONT_AND_BACK,GL_EMISSION,white));
    for(i=0;i<4;++i) {
        STEP(glViewport(8*i,0,8,H));
        STEP(glMatrixMode(GL_PROJECTION)); STEP(glLoadIdentity());
        STEP(glOrtho(15.875,16.125,probe_y[i]-.125,probe_y[i]+.125,-1,1));
        STEP(glMatrixMode(GL_MODELVIEW));
        STEP({ glBegin(GL_TRIANGLES);
            glNormal3f(-.70710678f,-.70710678f,0); glVertex2i(4,10);
            glNormal3f(.70710678f,-.70710678f,0); glVertex2i(28,10);
            glNormal3f(0,0,1); glVertex2i(16,28);
            glEnd(); });
    }
    return OK;
}

static int radeon_fbo_mip(const char *extensions,int sw) {
    static const GLubyte levels[][4]={{0,0,255,255},{255,0,255,255},{255,0,0,255},
                                      {255,255,0,255},{0,255,255,255},{255,255,255,255}};
    GLubyte layer[W*H*4];
    GLuint tex=0,fb=0;
    GLint previous=0;
    GLenum state=0;
    int level,n,i;
    if(!ext(extensions,"GL_EXT_framebuffer_object")) {
        if(!sw) return reason("GL_EXT_framebuffer_object unavailable",UNSUPPORTED);
        ant_text("reference_method","Analytic mip colours drawn by Apple software; software FBO unavailable");
        STEP(glColor3ub(0,255,0)); rect(0,0,W/2,H);
        STEP(glColor3ub(255,0,255)); rect(W/2,0,W/2,H);
        return OK;
    }
    void (*gen)(GLsizei,GLuint *)=dlsym(RTLD_DEFAULT,"glGenFramebuffersEXT");
    void (*bind)(GLenum,GLuint)=dlsym(RTLD_DEFAULT,"glBindFramebufferEXT");
    void (*attach)(GLenum,GLenum,GLenum,GLuint,GLint)=dlsym(RTLD_DEFAULT,"glFramebufferTexture2DEXT");
    GLenum (*status)(GLenum)=dlsym(RTLD_DEFAULT,"glCheckFramebufferStatusEXT");
    if(!gen || !bind || !attach || !status) return reason("Advertised FBO entry point missing",FAIL);
    if(sw) ant_text("reference_method","Apple software renders into mip zero and samples both levels");
    STEP(glGetIntegerv(FB_BINDING,&previous));
    STEP(glGenTextures(1,&tex)); STEP(glBindTexture(GL_TEXTURE_2D,tex));
    STEP(glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST_MIPMAP_NEAREST));
    STEP(glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST));
    /* A fresh texture has automatic mip generation disabled. Upload every level explicitly. */
    for(level=0,n=W;n;n/=2,++level) {
        for(i=0;i<n*n;++i) memcpy(layer+4*i,levels[level],4);
        ant_number("upload_mip_level",level);
        STEP(glTexImage2D(GL_TEXTURE_2D,level,GL_RGBA8,n,n,0,GL_RGBA,GL_UNSIGNED_BYTE,layer));
    }
    STEP(glBindTexture(GL_TEXTURE_2D,0));
    STEP(gen(1,&fb)); STEP(bind(FB,fb)); STEP(attach(FB,COLOR0,GL_TEXTURE_2D,tex,0));
    STEP(glDrawBuffer(COLOR0)); STEP(state=status(FB)); ant_number("fbo_status",state);
    if(broken) return FAIL;
    if(state!=COMPLETE) return reason("Mip-zero framebuffer incomplete",state==FORMAT_UNSUPPORTED?UNSUPPORTED:FAIL);
    ant_text("fbo_stage","geometry writes green to mip zero");
    STEP(glColor3ub(0,255,0)); rect(0,0,W,H);
    STEP(attach(FB,COLOR0,GL_TEXTURE_2D,0,0)); STEP(bind(FB,(GLuint)previous));
    /* No source readback here: the guest driver must preserve the newly rendered base
       and the untouched second level before sampling them on the original drawable. */
    STEP(glBindTexture(GL_TEXTURE_2D,tex)); STEP(glEnable(GL_TEXTURE_2D));
    STEP(glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE));
    ant_text("fbo_stage","left: one texel per pixel, LOD 0");
    radeon_quad(0,0,W/2,H,.5f,1,0);
    ant_text("fbo_stage","right: two texels per pixel, LOD 1");
    radeon_quad(W/2,0,W/2,H,1,2,0);
    return OK;
}
