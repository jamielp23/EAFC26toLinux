"""Compiles the runtime (runtime/, and the parts of LASRecomp it uses unchanged) with clang. Shared by the runtime's test and by
tests/game/start_game.py, so that neither needs CMake."""
import os
import subprocess
import zlib
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LAS = os.path.join(ROOT, 'reference', 'LASRecomp', 'runtime')
OWN = ['loader/module_loader.cpp', 'core/dispatch.cpp', 'core/memory.cpp', 'core/system.cpp', 'core/tls.cpp', 'core/host.cpp', 'core/start.cpp',
       'services/filesystem.cpp', 'services/romfs_image.cpp', 'services/saves.cpp',
       'services/modules.cpp', 'services/additions.cpp', 'services/network.cpp', 'services/audio.cpp', 'services/opus.cpp', 'services/controller.cpp',
       'services/applets.cpp', 'services/accounts.cpp', 'core/watch.cpp', 'core/window.cpp',
       'graphics/nvn.cpp', 'graphics/shaders.cpp', 'graphics/trace.cpp', 'graphics/vulkan.cpp']
THEIRS = ['kernel.c', 'ipc.c'] + [f'services/{n}.c' for n in ('acc', 'am', 'misc', 'nfp', 'time', 'hid_set')] + \
    [f'nvn/{n}.c' for n in ('objects', 'cmdbuf', 'formats', 'tegra', 'maxwell/translate')]


def view(to, guest):
    return f'{{ extern void nx_view_read(NvnTextureView *, uint64_t); nx_view_read({to}, {guest}); }}'


ONE_OLD = '''
    Snap s = snap(c);
    CmdRec *r = record(c, CMD_BIND_TEXTURES, 8, &s);
    r->x[0] = s.x[1]; r->x[1] = s.x[2]; r->x[2] = 1;
    memcpy(r->extra, &s.x[3], 8);
'''
ONE = ONE_OLD.replace('r->x[2] = 1;', 'r->x[2] = 1; r->x[6] = %d;')
# Corrections to LASRecomp's code. They go into a copy in the build folder: reference/ stays as it is. The text must be found exactly once.
with open(os.path.join(ROOT, 'runtime', 'graphics', 'maxwell_extra.inc')) as _f:
    EXTRA = _f.read()
LDG = 'OPM(0xeed0000000000000ull, 0xfff8000000000000ull) || OPM(0xeed8000000000000ull, 0xfff8000000000000ull)'
CORRECTIONS = {'kernel.c': [(
    # svcWaitProcessWideKeyAtomic gave up the mutex before it marked the key as waited for. The SDK only signals a key with that mark, so a
    # signal in between was never sent, and the thread slept for ever. The console's kernel marks the key first.
    '    mutex_release(mutex);\n    bool traced',
    '    __atomic_store_n(u32p(key), 1, __ATOMIC_SEQ_CST);\n    mutex_release(mutex);\n    bool traced'),
    # The report names the functions that a thread is in
    ('LOG("%s   frame %d: lr %llx\\n", prefix, i, (unsigned long long)*(uint64_t *)(uintptr_t)(fp + 8));',
     '{ extern const char *nx_where(uint64_t); uint64_t lr = *(uint64_t *)(uintptr_t)(fp + 8); LOG("%s   frame %d: %s\\n", prefix, i, nx_where(lr)); }')],
    # Requests can carry objects of a domain (services/applets.cpp)
    'ipc.c': [('for (int i = 0; i < nin; i++) req.domain_in_objs[i] = *(uint32_t *)(payload + 16 + dsize + 4 * i);',
               '''extern void nx_object_in(int, Service *);
            nx_object_in(0, NULL);
            for (int i = 0; i < nin && i < 8; i++) {
                req.domain_in_objs[i] = *(uint32_t *)(payload + 16 + dsize + 4 * i);
                nx_object_in(i, req.domain_in_objs[i] < 256 ? sess->domain->objs[req.domain_in_objs[i]] : NULL);
            }'''),
              ('        target->handler(target, &req, &resp);', '''        if (!sess->domain) {
            extern void nx_object_in(int, Service *);
            KObject *in = req.nmove ? handle_get(req.move_handles[0]) : NULL;
            nx_object_in(0, in && in->type == KOBJ_SESSION ? ((KSession *)in)->svc : NULL);
        }
        target->handler(target, &req, &resp);''')],
    # The accounts are ours (services/accounts.cpp), and the local player has another name
    'services/acc.c': [('SERVICE("acc:u0", acc_u0) {', 'void nx_acc_rest(Service *s, IpcReq *req, IpcResp *resp) {'), ('"Link"', '"Player"')],
    # The controller is ours, and fills the memory (services/controller.cpp)
    'services/hid_set.c': [('SERVICE("hid", hid) {', 'void nx_hid_mapped(KSharedMem *);\nvoid nx_hid_rest(Service *s, IpcReq *req, IpcResp *resp) {'),
                           ('if (!g_hid_shmem) g_hid_shmem = kernel_create_shared_memory(0x40000, NULL,', 'extern void nx_hid_mapped(KSharedMem *);\n        if (!g_hid_shmem) g_hid_shmem = kernel_create_shared_memory(0x40000, nx_hid_mapped,')],
    # Texture views have a smaller layout than LASRecomp's (graphics/nvn.cpp)
    'nvn/objects.c': [('memcpy(&e->view, AP(3), sizeof e->view);', view('&e->view', 'A(3)'))],
    'nvn/cmdbuf.c': [('memcpy(&rt.views[i], (void *)(uintptr_t)views[i], sizeof(NvnTextureView));', view('&rt.views[i]', 'views[i]')),
                     ('memcpy(&rt.dview, (void *)(uintptr_t)s.x[5], sizeof(NvnTextureView));', view('&rt.dview', 's.x[5]')),
                     ('memcpy(&ct.view, (void *)(uintptr_t)s.x[2], sizeof ct.view);', view('&ct.view', 's.x[2]')),
                     ('memcpy(&t->view, (void *)(uintptr_t)view, sizeof t->view);', view('&t->view', 'view')),
                     # Textures and samplers bound apart from each other have places of their own (x[6]: 1 a texture, 2 a sampler)
                     ('NVN(nvnCommandBufferBindSeparateTextures) { record_copy(c, CMD_BIND_TEXTURES, 4, (uint32_t)A(3) * 8); }',
                      'NVN(nvnCommandBufferBindSeparateTextures) { record_copy(c, CMD_BIND_TEXTURES, 4, (uint32_t)A(3) * 8)->x[6] = 1; }'),
                     ('NVN(nvnCommandBufferBindSeparateSamplers) { (void)c; }', 'NVN(nvnCommandBufferBindSeparateSamplers) { record_copy(c, CMD_BIND_TEXTURES, 4, (uint32_t)A(3) * 8)->x[6] = 2; }'),
                     ('NVN(nvnCommandBufferBindTextures) { record_copy(c, CMD_BIND_TEXTURES, 4, (uint32_t)A(3) * 8); }',
                      'NVN(nvnCommandBufferBindTextures) { record_copy(c, CMD_BIND_TEXTURES, 4, (uint32_t)A(3) * 8)->x[6] = 0; }'),
                     *[(f'NVN(nvnCommandBufferBind{n}) {{{old}}}', f'NVN(nvnCommandBufferBind{n}) {{{ONE % k}}}') for n, old, k in
                       (('Texture', ONE_OLD, 0), ('SeparateTexture', ONE_OLD, 1), ('SeparateSampler', ' (void)c; ', 2))]],
    # Shader instructions that the translator lacks (graphics/maxwell_extra.inc)
    'nvn/maxwell/translate.c': [
        # Branches as nested ifs and loops, as LASRecomp has it on AMD: compilers take many times longer over one big switch in a loop
        ('bool maxwell_glsl_structured;', 'bool maxwell_glsl_structured = true;'),
        # A jump table lies in the shader's constants. LASRecomp takes them from behind the code; here they are given (maxwell_x_constants), because
        # the code alone is passed on. Without its table, every instruction is a possible target, and the driver needs half a minute.
        ('static bool brx_table_labels(', 'const uint8_t *maxwell_x_constants; size_t maxwell_x_constants_size;\nstatic bool brx_table_labels('),
        ('if (all || const_offset >= 0x10000 || const_offset < 0x80) return false;', 'if (all || !maxwell_x_constants) return false;'),
        ('    int64_t limit = table + 4 * 256;', '    int64_t limit = table + 4 * 256;\n    if (limit > (int64_t)maxwell_x_constants_size) limit = (int64_t)maxwell_x_constants_size;'),
        ('const uint8_t *tab = blob + const_offset + table;', 'const uint8_t *tab = maxwell_x_constants + table;'),
        # AMD's driver turns an array of up to 64 words that is read at a calculated place into a chain of conditions for each access, and
        # then needs time that grows with the square of their number: 600 accesses took 10 s, with 128 words 0.1 s
        ('        if (declared > need) need = declared;', '        if (declared > need) need = declared;\n        if (need < 512) need = 512;'),
        ('    bool fail;\n    bool branchy;', '    uint32_t x_float, x_whole, x_image, x_raw, x_atomic;  // by kind of view: descriptor arrays in use\n'
         '    bool x_sampler, x_compare, x_shared, x_vote, x_memory, x_memory_store, x_zero;\n    bool fail;\n    bool branchy;'),
        ('static void emit_tex(Ctx *c, uint64_t w, bool bindless) {', '#define X_SHARED_WORDS 8192u\n#define X_BOUND 17\n#define X_BOUND_MOST 32\n#define X_RANGES 19\n#define X_RANGES_MOST 2048\n' + EXTRA + '\nstatic void emit_tex(Ctx *c, uint64_t w, bool bindless) {'),
        ('        if (bits(w, 40, 1)) fail(c, "bfe brev");\n        sprintf(t, sgn ? "bfe_s(%s, %s)" : "bfe_u(%s, %s)", R(a), bv);',
         '        char rv[80];\n        if (bits(w, 40, 1) && !c->glsl) fail(c, "bfe brev");\n        sprintf(rv, bits(w, 40, 1) ? "bitfieldReverse(%s)" : "%s", R(a));\n'
         '        sprintf(t, sgn ? "bfe_s(%s, %s)" : "bfe_u(%s, %s)", rv, bv);'),
        ('    if (bindless) { fail(c, "bindless tex"); return; }', '    if (bindless) { x_texture(c, w, false); return; }'),
        ('    } else if (%s) {' % LDG, '    } else if (c->glsl && (%s)) {\n        x_memory(c, w);\n    } else if (%s) {' % (LDG, LDG)),
        ('    } else {\n        fail(c, "unknown instruction', '    } else if (!c->glsl || !x_instruction(c, w)) {\n        fail(c, "unknown instruction'),
        # Multiplications marked DNZ: 0 times anything, even infinity or what is not a number, is 0 (Mesa's sm50.rs, OpFMul and OpFFma)
        ('        sprintf(t, "(%s * %s%s)", F(R(a)), NA(F(B(true)), bits(w, 48, 1), false), scale[bits(w, 41, 3)]);',
         '        sprintf(t, x_zero_wins(c, bits(w, 45, 1)) ? "(x_mulz(%s, %s)%s)" : "(%s * %s%s)", F(R(a)), NA(F(B(true)), bits(w, 48, 1), false), scale[bits(w, 41, 3)]);'),
        ('        sprintf(t, "(%s * as_type<float>(0x%08xu))", F(R(a))', '        sprintf(t, x_zero_wins(c, bits(w, 54, 1)) ? "x_mulz(%s, as_type<float>(0x%08xu))" : "(%s * as_type<float>(0x%08xu))", F(R(a))'),
        ('        sprintf(t, "fma(%s, %s, %s)", F(R(a)), NA(F(bv)', '        sprintf(t, x_zero_wins(c, bits(w, 54, 1)) ? "x_fmaz(%s, %s, %s)" : "fma(%s, %s, %s)", F(R(a)), NA(F(bv)'),
        ('    sp(&s, "%s", glsl_prelude + sizeof', '    x_extensions(c, &s);\n    sp(&s, "%s", glsl_prelude + sizeof'),
        ('    sp(&s, "void main() {\\n");\n    if (stage == STAGE_VERTEX) {\n        sp(&s, "  gl_Position', '    x_declare(c, &s);\n    sp(&s, "void main() {\\n");\n    if (stage == STAGE_VERTEX) {\n        sp(&s, "  gl_Position')]}
INCLUDE = [os.path.join(ROOT, 'runtime', d) for d in ('include', 'loader', 'core')] + [LAS]


def corrected(f, folder):
    """Writes the corrected copy of one of LASRecomp's files and returns its path."""
    with open(os.path.join(LAS, f)) as h:
        text = h.read()
    for old, new in CORRECTIONS[f]:
        if text.count(old) != 1:
            raise ValueError(f'{f}: the place to correct was not found')
        text = text.replace(old, new)
    path = os.path.join(folder, os.path.basename(f))
    with open(path, 'w') as h:
        h.write(text)
    return path


def build(folder):
    """Returns the object files. Everything is compiled each time: it takes seconds."""
    os.makedirs(folder, exist_ok=True)
    inc = [x for d in INCLUDE for x in ('-I', d)]
    jobs = []
    with open(corrected('nvn/maxwell/translate.c', folder), 'rb') as f:  # (what the shaders look like: see start_ahead in graphics/vulkan.cpp)
        translator = f'-DNX_TRANSLATOR="{zlib.crc32(f.read()):08x}"'
    for f in OWN:
        jobs.append(['clang++', '-std=c++20', '-O2', '-Wall', '-Wextra', '-Wno-unused-parameter', *([translator] if f == 'graphics/vulkan.cpp' else []), '-c', os.path.join(ROOT, 'runtime', f)])
    for f in THEIRS:  # (its system call entry gets another name: core/dispatch.cpp has ours in front of it)
        source = os.path.join(LAS, f)
        if f in CORRECTIONS:
            source = corrected(f, folder)
        jobs.append(['clang', '-std=gnu11', '-D_GNU_SOURCE', '-O2', '-w', '-Drt_svc=las_svc', '-I', os.path.dirname(os.path.join(LAS, f)), '-c', source])
    for j in jobs:
        if j[-1].endswith('am.c'):  # (services/additions.cpp completes some of its answers)
            j.insert(1, '-Dservice_new=nx_service_new')
        if j[-1].endswith('time.c'):
            j.insert(1, '-Dkernel_create_shared_memory=nx_time_memory')
    objects = [os.path.join(folder, os.path.basename(j[-1]) + '.o') for j in jobs]

    def one(i):
        subprocess.run([*jobs[i], '-g', '-fno-strict-aliasing', '-march=x86-64-v3', *inc, '-o', objects[i]], check=True)
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(one, range(len(jobs))))
    return objects


def link(objects, out):
    with open(out + '.rsp', 'w') as f:
        f.write('\n'.join(f'"{o}"' for o in objects))
    subprocess.run(['clang++', '-fuse-ld=lld', '@' + out + '.rsp', '-lm', '-ldl', '-lvulkan', '-o', out], check=True)
