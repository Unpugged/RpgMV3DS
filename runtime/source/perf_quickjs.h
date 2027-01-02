/* The performance recorder's view of QuickJS (PugRpgRuntime's perf.h). Included at the end of quickjs.c, because it needs
 * the engine's private structures. */
#include <stdio.h>
#include "perf.h"

static JSContext* perf_ctx;
extern char game_root[256];   /* main.c */

/* From js.c: the context to look at, or NULL before it goes away. */
void perf_quickjs_context(JSContext* ctx) { perf_ctx = ctx; }

/* The game may be stopped anywhere, so nothing is trusted. A line is that of the function's last call. */
int host_perf_stack(PerfPlace* out, int max)
{
    if (!perf_ctx) return 0;
    int n = 0;
    bool first = true;
    for (const JSStackFrame* sf = perf_ctx->rt->current_stack_frame; sf && n + 1 < max && perf_readable(sf, sizeof(*sf)); sf = sf->prev_frame)
    {
        if (JS_VALUE_GET_TAG(sf->cur_func) != JS_TAG_OBJECT) continue;
        const JSObject* p = JS_VALUE_GET_OBJ(sf->cur_func);
        if (!perf_readable(p, sizeof(*p))) continue;
        if (js_class_has_bytecode(p->class_id))
        {
            const JSFunctionBytecode* b = p->u.func.function_bytecode;
            if (!perf_readable(b, sizeof(*b))) continue;
            if (first && sf->cur_pc > b->byte_code_buf && sf->cur_pc <= b->byte_code_buf + b->byte_code_len)
                out[n++] = (PerfPlace){ (u32)sf->cur_pc, (u32)b, (u32)b->byte_code_buf, PERF_LINE };
            out[n++] = (PerfPlace){ (u32)b, 0, (u32)b->byte_code_buf, PERF_CODE };
        }
        else if (p->class_id == JS_CLASS_C_FUNCTION)
            out[n++] = (PerfPlace){ (u32)p->u.cfunc.c_function.generic, (u16)p->u.cfunc.magic, (u32)p, PERF_NATIVE };
        first = false;
    }
    return n;
}

void host_perf_name(const PerfPlace* p, char* out, size_t size)
{
    JSContext* ctx = perf_ctx;
    if (!ctx) return;
    if (p->kind == PERF_NATIVE)
    {
        JSObject* o = (JSObject*)p->check;
        const char* name = NULL;
        if (perf_readable(o, sizeof(*o)) && o->class_id == JS_CLASS_C_FUNCTION && (u32)o->u.cfunc.c_function.generic == p->a && JS_REF_COUNT(o) > 0)
            name = get_func_name(ctx, JS_MKPTR(JS_TAG_OBJECT, o));
        snprintf(out, size, "%s\t[built in]\t", name && name[0] ? name : "built-in function");
        if (name) JS_FreeCString(ctx, name);
        return;
    }
    JSFunctionBytecode* b = (JSFunctionBytecode*)(p->kind == PERF_LINE ? p->b : p->a);
    if (!perf_readable(b, sizeof(*b)) || (u32)b->byte_code_buf != p->check) { snprintf(out, size, "(gone)\t\t"); return; }
    const char* full = JS_AtomToCString(ctx, b->filename);
    const char* file = full ? full : "?";
    size_t root = strlen(game_root);
    if (!strncmp(file, game_root, root)) file += root;
    if (p->kind == PERF_LINE)
    {
        int col, line = find_line_num(ctx, b, (uint32_t)((const uint8_t*)p->a - b->byte_code_buf - 1), &col);
        snprintf(out, size, "line %d\t%s\t%d", line, file, line);
    }
    else
    {
        const char* name = b->func_name != JS_ATOM_NULL ? JS_AtomToCString(ctx, b->func_name) : NULL;
        snprintf(out, size, "%s\t%s\t%d", name && name[0] > ' ' && name[0] != '<' ? name : "anonymous", file, b->line_num);
        if (name) JS_FreeCString(ctx, name);
    }
    if (full) JS_FreeCString(ctx, full);
}
