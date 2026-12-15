#include "../python/py_common.h"
#include <zx.h>

/* The key belongs to this module instance. No binding escapes Context.run,
 * even if the callback raises or another Context is entered recursively. */
static Value active(Value state) {
  Value bound = zxv_async_get(state);
  return py_absent(bound) ? zx_get(state, "root") : bound;
}

static Value lookup(Value context, Value variable) {
  Value keys = zx_get(context, "vars");
  int i = (int)zx_number(zx_method(keys, "indexOf", variable));
  return i < 0 ? zx_undefined() : zx_get(zx_get(context, "values"), i);
}

static void update(Value context, Value variable, Value value) {
  Value keys = zx_get(context, "vars"), values = zx_get(context, "values");
  int i = (int)zx_number(zx_method(keys, "indexOf", variable));
  if (zx_equal(value, zx_undefined())) {
    if (i >= 0) {
      zx_method(keys, "splice", i, 1);
      zx_method(values, "splice", i, 1);
    }
  } else if (i >= 0) {
    zx_set(values, i, value);
  } else {
    zx_method(keys, "push", variable);
    zx_method(values, "push", value);
  }
}

static Value get_var(Value variable, Value args) {
  Value value = lookup(active(zx_get(variable, "state")), variable);
  if (!zx_equal(value, zx_undefined())) {
    return value;
  }
  if (zx_length(args)) {
    return zx_get(args, 0);
  }
  Value initial = zx_get(variable, "initial");
  if (zx_equal(initial, zx_undefined())) {
    py_throw_val("LookupError", zx_get(variable, "name"));
  }
  return initial;
}

static Value set_var(Value variable, Value args) {
  if (zx_length(args) != 1) {
    py_throw("TypeError", "set requires one value");
  }
  Value state = zx_get(variable, "state"), context = active(state);
  Value old = lookup(context, variable);
  Value token =
      zx_props("var", variable, "context", context, "old_value",
               zx_equal(old, zx_undefined()) ? zx_get(state, "missing") : old);
  update(context, variable, zx_get(args, 0));
  return token;
}

static Value reset_var(Value variable, Value args) {
  Value token = zx_get(args, 0);
  if (py_absent(token) || py_absent(zx_get(token, "context"))) {
    py_throw("TypeError", "expected a Token");
  }
  if (zx_truth(zx_get(token, "used"))) {
    py_throw("RuntimeError", "Token has already been used");
  }
  Value state = zx_get(variable, "state"), context = active(state);
  if (!zx_equal(zx_get(token, "var"), variable) ||
      !zx_equal(zx_get(token, "context"), context)) {
    py_throw("ValueError", "Token was created by a different ContextVar or Context");
  }
  Value old = zx_get(token, "old_value");
  update(context, variable,
         zx_equal(old, zx_get(state, "missing")) ? zx_undefined() : old);
  zx_set(token, "used", zx_bool(1));
  return zx_null();
}

static Value variable(Value state, Value args) {
  Value kw;
  size_t n = py_split_args(args, &kw);
  if (n != 1 || !zxv_is_string(zx_get(args, 0))) {
    py_throw("TypeError", "a ContextVar requires a string name");
  }
  Value self = zx_props("state", state, "name", zx_get(args, 0), "initial",
                        py_arg(args, n, 1, kw, "default", zx_undefined()));
  zx_set(self, "get", zxv_bind(get_var, self));
  zx_set(self, "set", zxv_bind(set_var, self));
  zx_set(self, "reset", zxv_bind(reset_var, self));
  return self;
}

static Value invoke(Value call, Value ignored) {
  (void)ignored;
  Value self = zx_get(call, 0), args = zx_get(call, 1);
  return zxv_async_run(zx_get(self, "state"), self, zx_get(args, 0),
                       zx_method(args, "slice", 1));
}

static Value run_context(Value self, Value args) {
  if (zx_truth(zx_get(self, "entered"))) {
    py_throw("RuntimeError", "cannot enter an already entered Context");
  }
  if (!zx_length(args)) {
    py_throw("TypeError", "run requires a callable");
  }
  zx_set(self, "entered", zx_bool(1));
  Value outcome = zxv_protect(zxv_bind(invoke, zx_list(self, args)));
  zx_set(self, "entered", zx_bool(0));
  if (!zx_truth(zx_get(outcome, 0))) {
    zxv_throw(zx_get(outcome, 1));
  }
  return zx_get(outcome, 1);
}

static Value context_item(Value self, Value args) {
  Value v = lookup(self, zx_get(args, 0));
  if (zx_equal(v, zx_undefined())) {
    py_throw("KeyError", "variable has no value in this Context");
  }
  return v;
}

static Value context_get(Value self, Value args) {
  Value v = lookup(self, zx_get(args, 0));
  if (!zx_equal(v, zx_undefined())) {
    return v;
  }
  return zx_length(args) > 1 ? zx_get(args, 1) : zx_null();
}

static Value make_context(Value state, Value source);

static Value copy(Value self, Value args) {
  (void)args;
  return make_context(zx_get(self, "state"), self);
}

static Value make_context(Value state, Value source) {
  Value self = zx_props("state", state);
  zx_set(self, "vars",
         py_absent(source) ? zx_array() : zx_method(zx_get(source, "vars"), "slice"));
  zx_set(self, "values",
         py_absent(source) ? zx_array() : zx_method(zx_get(source, "values"), "slice"));
  zx_set(self, "run", zxv_bind(run_context, self));
  zx_set(self, "copy", zxv_bind(copy, self));
  zx_set(self, "get", zxv_bind(context_get, self));
  zx_set(self, "__getitem__", zxv_bind(context_item, self));
  return self;
}

static Value snapshot(Value state, Value args) {
  (void)args;
  return make_context(state, active(state));
}

static Value empty_context(Value state, Value args) {
  (void)args;
  return make_context(state, zx_null());
}

static void zx_module_init(void) {
  Value state = zx_props("missing", zx_object());
  zx_set(state, "root", make_context(state, zx_null()));
  zxv_export("Token", zx_props("MISSING", zx_get(state, "missing")),
             "{ MISSING: object }");
  zxv_export("ContextVar", zxv_bind(variable, state),
             "(name: string, options?: any) => any");
  zxv_export("Context", zxv_bind(empty_context, state), "() => any");
  zxv_export("copy_context", zxv_bind(snapshot, state), "() => any");
}
