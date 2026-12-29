#ifndef YIADOM_CHECK_H
#define YIADOM_CHECK_H

/* A check made while compiling, for C99, which has no _Static_assert: when
   cond is false the array's size is -1 and the build stops at this line. */
#define STATIC_ASSERT(cond, name) typedef char static_assert_##name[(cond) ? 1 : -1]

#endif
