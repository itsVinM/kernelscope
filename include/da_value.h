#ifndef DA_VALUE_H
#define DA_VALUE_H

#include <stddef.h>
#include <stdint.h>

typedef enum da_vtype {
    DA_V_NULL,
    DA_V_BOOL,
    DA_V_NUMBER,
    DA_V_STRING,
    DA_V_ARRAY,
    DA_V_OBJECT
} da_vtype;

typedef enum da_num_kind {
    DA_NUM_SIGNED,
    DA_NUM_UNSIGNED,
    DA_NUM_REAL
} da_num_kind;

typedef struct da_value da_value;

typedef struct da_pair {
    char *key;
    da_value *value;
} da_pair;

struct da_value {
    da_vtype type;
    union {
        int boolean;
        struct {
            da_num_kind kind;
            long long i;
            unsigned long long u;
            double d;
        } number;
        char *string;
        struct {
            da_value **items;
            size_t len;
            size_t cap;
        } array;
        struct {
            da_pair *pairs;
            size_t len;
            size_t cap;
        } object;
    } as;
};

da_value *da_v_null(void);
da_value *da_v_bool(int value);
da_value *da_v_int(long long value);
da_value *da_v_uint(unsigned long long value);
da_value *da_v_real(double value);
da_value *da_v_str(const char *value);
da_value *da_v_strn(const char *value, size_t len);
da_value *da_v_array(void);
da_value *da_v_object(void);
da_value *da_v_clone(const da_value *value);
void da_v_free(da_value *value);

int da_v_obj_set(da_value *object, const char *key, da_value *value);
void da_v_obj_set_str(da_value *object, const char *key, const char *value);
void da_v_obj_set_int(da_value *object, const char *key, long long value);
void da_v_obj_set_uint(da_value *object, const char *key,
                       unsigned long long value);
void da_v_obj_set_bool(da_value *object, const char *key, int value);
void da_v_obj_set_null(da_value *object, const char *key);
da_value *da_v_obj_get(const da_value *object, const char *key);
size_t da_v_obj_len(const da_value *object);
const char *da_v_obj_key_at(const da_value *object, size_t index);
da_value *da_v_obj_val_at(const da_value *object, size_t index);

int da_v_arr_push(da_value *array, da_value *value);
size_t da_v_arr_len(const da_value *array);
da_value *da_v_arr_get(const da_value *array, size_t index);

const char *da_v_as_string(const da_value *value);
int da_v_as_bool(const da_value *value, int *out);
int da_v_as_u64(const da_value *value, uint64_t *out);
int da_v_as_i64(const da_value *value, int64_t *out);

da_value *da_v_parse_json(const char *text, char *err, size_t errsz);
char *da_v_to_json(const da_value *value, int pretty);

da_value *da_v_parse_yaml(const char *text, char *err, size_t errsz);
char *da_v_to_yaml(const da_value *value);

#endif /* DA_VALUE_H */
