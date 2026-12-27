#include "../python/py_common.h"
#include "../python/py_text.h"
#include <zx.h>

/* The key belongs to this module instance. No binding escapes Context.run,
 * even if the callback raises or another Context is entered recursively. */
static Value active(Value state) {
  Value bound = zxv_async_get(state);
  return py_absent(bound) ? zx_get(state, "root") : bound;
}

static Value lookup(Value context, Value variable) {
  Value keys = zx_get(context, "vars");
  int i = (int)zxv_index(keys, variable, 0);
  return i < 0 ? zx_undefined() : zx_get(zx_get(context, "bindings"), i);
}

static void update(Value context, Value variable, Value value) {
  Value keys = zx_get(context, "vars"), values = zx_get(context, "bindings");
  if (zx_truth(zx_get(context, "shared"))) {
    keys = py_list_copy(keys);
    values = py_list_copy(values);
    zx_set(context, "vars", keys);
    zx_set(context, "bindings", values);
    zx_set(context, "shared", zx_bool(0));
  }
  int i = (int)zxv_index(keys, variable, 0);
  if (zx_equal(value, zx_undefined())) {
    if (i >= 0) {
      zxv_splice(keys, i, 1, zx_undefined());
      zxv_splice(values, i, 1, zx_undefined());
    }
  } else if (i >= 0) {
    zx_set(values, i, value);
  } else {
    zxv_append(keys, variable);
    zxv_append(values, value);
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
                       zxv_range(args, 1, zx_length(args) - 1));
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

/* Snapshot iterators hold the current bindings. A write detaches the two
 * parallel arrays so copies, keys, values and pairs all see their old state. */
static Value iterator_self(Value self, Value args) {
  (void)args;
  return self;
}

static Value iterator_step(Value self, Value args) {
  (void)args;
  Value keys = zx_get(self, "keys"), values = zx_get(self, "values");
  int index = (int)zx_number(zx_get(self, "pos"));
  if (index >= zx_length(keys)) {
    return zx_props("done", zx_bool(1));
  }
  zx_set(self, "pos", index + 1);
  Value mode = zx_get(self, "$iteratorName");
  Value item =
      zx_equal(mode, "keys") ? zx_get(keys, index)
      : zx_equal(mode, "values")
          ? zx_get(values, index)
          : py_tuple_from_array(zx_list(zx_get(keys, index), zx_get(values, index)));
  return zx_props("done", zx_bool(0), "value", item);
}

static Value iterator_next(Value self, Value args) {
  Value step = iterator_step(self, args);
  if (zx_truth(zx_get(step, "done"))) {
    Value types = zxv_import("ziran/python/exceptions.c", "types");
    zxv_throw(zx_call(zx_get(types, "StopIteration")));
  }
  return zx_get(step, "value");
}

static Value entries(Value closure, Value args) {
  Value self = zx_get(closure, 0), name = zx_get(closure, 1);
  if (zx_length(args)) {
    py_throw_val("TypeError", zx_join("Context.", name, "() takes no arguments (",
                                      py_digits(zx_length(args)), " given)"));
  }
  zx_set(self, "shared", zx_bool(1));
  Value it = zx_props("keys", zx_get(self, "vars"), "values", zx_get(self, "bindings"),
                      "pos", 0, "$iteratorName", name);
  zx_set(it, "__iter__", zxv_bind(iterator_self, it));
  zx_set(it, "__next__", zxv_bind(iterator_next, it));
  zx_set(it, "next", zxv_bind(iterator_step, it));
  return it;
}

static Value context_length(Value self, Value args) {
  (void)args;
  return zx(zx_length(zx_get(self, "vars")));
}

static Value make_context(Value state, Value source) {
  Value self = zx_props("state", state);
  if (py_absent(source)) {
    zx_set(self, "vars", zx_array());
    zx_set(self, "bindings", zx_array());
  } else {
    zx_set(self, "vars", zx_get(source, "vars"));
    zx_set(self, "bindings", zx_get(source, "bindings"));
    zx_set(self, "shared", zx_bool(1));
    zx_set(source, "shared", zx_bool(1));
  }
  Value keys = zxv_bind(entries, zx_list(self, "keys"));
  zx_set(self, "keys", keys);
  zx_set(self, "__iter__", keys);
  zx_set(self, "__len__", zxv_bind(context_length, self));
  zx_set(self, "items", zxv_bind(entries, zx_list(self, "items")));
  zx_set(self, "values", zxv_bind(entries, zx_list(self, "values")));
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
  zxv_export("Token", zx_props("MISSING", zx_get(state, "missing")));
  zxv_export("ContextVar", zxv_bind(variable, state));
  zxv_export("Context", zxv_bind(empty_context, state));
  zxv_export("copy_context", zxv_bind(snapshot, state));
}
