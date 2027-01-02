/* shaderqueue: the threads shaders compile on, and what waits for them
 * (Source/Core/VideoCommon/AsyncShaderCompiler.c), with items that compile
 * nothing.
 *
 *    shaderqueue
 *
 * Between two looks of the video thread a worker has enough to do, an item that
 * waits for a busy worker is taken by an idle one, what a draw waits for is not
 * behind much that is less urgent, what is not wanted any more is not compiled,
 * and each item comes back once, compiled or not, with workers started and
 * stopped meanwhile. Deferred, the video thread alone starts what is for the
 * driver's threads, a few at each look, after what the workers make for it.
 * Prints PASS, or what was wrong; one that waits for ever is
 * what shaderqueue.sh stops.
 *
 * C89: builds on Linux and Windows. */
#include "../../Source/Core/VideoCommon/AsyncShaderCompiler.c"

#include <stdio.h>

#include <retro_timers.h>

#define ITEMS 4000
#define URGENT ASYNC_SHADER_PRIORITY_DRAW
#define LATER 300

struct item
{
   struct async_shader_work work; /* first */
   int is_gate;                   /* compiles for as long as the gate is shut */
   int order;                     /* when it compiled, from 1 */
   int given_back;
   uintptr_t thread;              /* it compiled on */
   struct item *needs;            /* queued again until that is back */
};

static struct item items[ITEMS];
static retro_atomic_int_t gate;
static retro_atomic_int_t compiled;
static int failures;

/* What the core has elsewhere */
void common_log(int level, int type, const char *file, int line, const char *format, ...)
{
   (void)level;
   (void)type;
   (void)file;
   (void)line;
   (void)format;
}
void common_set_current_thread_name(const char *name) { (void)name; }
void common_lower_current_thread_priority(void) { }
void common_join_thread(sthread_t **thread)
{
   sthread_join(*thread);
   *thread = NULL;
}
void shader_arena_prepare(size_t text_size, int texts)
{
   (void)text_size;
   (void)texts;
}
core_system_t *core_system_instance(void) { return NULL; }
bool core_is_stopping(core_system_t *system)
{
   (void)system;
   return false;
}

static void item_compile(struct async_shader_work *work)
{
   struct item *item = (struct item *)work;
   while (item->is_gate && !retro_atomic_load_acquire_int(&gate))
      retro_sleep(1);
   item->thread = sthread_get_current_thread_id();
   item->order = retro_atomic_fetch_add_int(&compiled, 1) + 1;
}

/* A start, as a pipeline whose shader may not be there yet */
static void start_back(struct async_shader_work *work)
{
   struct item *item = (struct item *)work;
   if (item->needs && !item->needs->given_back)
      async_shader_compiler_queue(work, work->priority);
   else
      item->given_back++;
}

static void item_back(struct async_shader_work *work) { ((struct item *)work)->given_back++; }

static void start(u32 workers)
{
   int i;
   memset(items, 0, sizeof(items));
   for (i = 0; i < ITEMS; i++)
   {
      items[i].work.compile  = item_compile;
      items[i].work.retrieve = item_back;
      items[i].work.discard  = item_back;
   }
   retro_atomic_int_init(&gate, 0);
   retro_atomic_int_init(&compiled, 0);
   async_shader_compiler_init();
   async_shader_compiler_resize(workers);
}

/* Compiled by now, or until there are so many, with nothing of the video thread's meanwhile */
static void wait_for(int count)
{
   while (retro_atomic_load_acquire_int(&compiled) < count)
      retro_sleep(1);
}

/* The worker at its gate: what is queued next waits behind it */
static void queue_gate(struct item *item)
{
   item->is_gate = 1;
   async_shader_compiler_queue(&item->work, URGENT);
   while (!retro_atomic_load_acquire_int(&s_compiler.busy_workers))
      retro_sleep(1);
}

static void finish(const char *what, int count, int is_right)
{
   int i;
   retro_atomic_store_release_int(&gate, 1);
   async_shader_compiler_wait();
   async_shader_compiler_retrieve();
   for (i = 0; i < count; i++)
      is_right &= items[i].given_back == 1;
   async_shader_compiler_stop();
   async_shader_compiler_free();
   printf("shaderqueue %s: %s\n", what, is_right ? "PASS" : "FAIL");
   fflush(stdout);
   failures += !is_right;
}

static void test_ahead(void)
{
   int i;
   start(1);
   queue_gate(&items[0]);
   for (i = 1; i <= 20; i++)
      async_shader_compiler_queue(&items[i].work, URGENT);
   retro_atomic_store_release_int(&gate, 1);
   wait_for(1 + 6);
   finish("enough until the next look", 21, 1);
}

static void test_urgent(void)
{
   int i;
   start(1);
   queue_gate(&items[0]);
   for (i = 1; i <= 20; i++)
      async_shader_compiler_queue(&items[i].work, LATER);
   async_shader_compiler_queue(&items[21].work, URGENT);
   retro_atomic_store_release_int(&gate, 1);
   while (!items[21].given_back)
   {
      async_shader_compiler_poll();
      retro_sleep(1);
   }
   /* behind the gate, the two handed over, and the two more while it is handed over */
   finish("what a draw waits for first", 22, items[21].order <= 5);
}

static void test_idle(void)
{
   int i;
   start(2);
   queue_gate(&items[0]);
   for (i = 1; i <= 6; i++)
      async_shader_compiler_queue(&items[i].work, URGENT);
   /* all but the gate, by the one that is not at it */
   wait_for(6);
   finish("an idle worker takes what waits for a busy one", 7, items[0].order == 0);
}

static bool is_odd(struct async_shader_work *work)
{
   return ((struct item *)work - items) % 2 != 0;
}

/* Those that wait and are not wanted do not compile, and the others do */
static void test_drop(void)
{
   int is_right = 1;
   int i;
   start(1);
   queue_gate(&items[0]);
   for (i = 1; i <= 100; i++)
      async_shader_compiler_queue(&items[i].work, URGENT);
   async_shader_compiler_drop(is_odd);
   /* the worker has the first few, whatever they are */
   for (i = 1 + WORKER_SLOTS; i <= 100; i++)
      is_right &= items[i].given_back == i % 2;
   retro_atomic_store_release_int(&gate, 1);
   async_shader_compiler_wait();
   for (i = 1 + WORKER_SLOTS; i <= 100; i++)
      is_right &= (items[i].order == 0) == i % 2;
   finish("what is not wanted is dropped", 101, is_right);
}

static bool puts_odd_behind(struct async_shader_work *work)
{
   work->priority = is_odd(work) ? LATER : URGENT;
   return false;
}

/* Those that are put behind the others compile after them */
static void test_behind(void)
{
   int first_behind = ITEMS;
   int last_before = 0;
   int is_right;
   int i;
   start(1);
   queue_gate(&items[0]);
   for (i = 1; i <= 100; i++)
      async_shader_compiler_queue(&items[i].work, URGENT);
   async_shader_compiler_drop(puts_odd_behind);
   retro_atomic_store_release_int(&gate, 1);
   async_shader_compiler_wait();
   /* but for the first few, which the worker has */
   for (i = 1 + WORKER_SLOTS; i <= 100; i++)
   {
      if (i % 2 && items[i].order < first_behind)
         first_behind = items[i].order;
      else if (i % 2 == 0 && items[i].order > last_before)
         last_before = items[i].order;
   }
   is_right = last_before < first_behind;
   finish("what is put behind the others waits for them", 101, is_right);
}

static void test_once(void)
{
   u32 seed = 1;
   int i;
   start(4);
   retro_atomic_store_release_int(&gate, 1);
   for (i = 0; i < ITEMS; i++)
   {
      seed = seed * 1103515245u + 12345u;
      async_shader_compiler_queue(&items[i].work, (seed >> 16) & 1 ? URGENT : LATER);
      if ((seed >> 17) % 7 == 0)
         async_shader_compiler_poll();
      if ((seed >> 17) % 97 == 0)
         async_shader_compiler_retrieve();
      if (i % 500 == 499)
         async_shader_compiler_resize(1 + (seed >> 20) % 5);
      if (i == ITEMS / 2)
         async_shader_compiler_clear();
   }
   finish("each item once", ITEMS, 1);
}

/* Half of them starts, each of the shader before it, with and without workers */
static void test_deferred(u32 workers, const char *what)
{
   const uintptr_t here = sthread_get_current_thread_id();
   int is_right = 1;
   int back = 0;
   int i;
   start(workers);
   async_shader_compiler_set_deferred(true);
   is_right &= !async_shader_compiler_has_workers() && async_shader_compiler_is_deferred();
   retro_atomic_store_release_int(&gate, 1);
   for (i = 0; i < ITEMS; i++)
   {
      if (i % 2)
      {
         items[i].needs            = &items[i - 1];
         items[i].work.starts_only = true;
         items[i].work.retrieve    = start_back;
      }
      async_shader_compiler_queue(&items[i].work, i % 3 ? URGENT : LATER);
      if (i % 5 == 0)
         async_shader_compiler_poll();
      if (i == ITEMS / 2)
         async_shader_compiler_resize(workers ? workers + 1 : 0);
   }
   /* none but at a look, and a few at each */
   for (i = 1; i < ITEMS; i += 2)
      is_right &= !items[i].order;
   async_shader_compiler_retrieve();
   for (i = 1; i < ITEMS; i += 2)
      back += items[i].given_back;
   is_right &= back <= DEFERRED_STARTS_PER_RETRIEVE;
   while (async_shader_compiler_has_pending() || async_shader_compiler_has_completed())
   {
      async_shader_compiler_wait();
      async_shader_compiler_retrieve();
   }
   for (i = 0; i < ITEMS; i++)
      is_right &= (items[i].thread == here) == (i % 2 || !workers);
   finish(what, ITEMS, is_right);
}

int main(void)
{
   test_ahead();
   test_urgent();
   test_idle();
   test_drop();
   test_behind();
   test_once();
   test_deferred(0, "deferred, the video thread alone");
   test_deferred(1, "deferred, with a worker");
   test_deferred(4, "deferred, with more");
   return failures != 0;
}
