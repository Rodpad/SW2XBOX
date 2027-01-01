static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER, m2 = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static void *waiter(void *a){ (void)a; __wrap_pthread_mutex_lock(&m); for(;;) __wrap_pthread_cond_wait(&c,&m); }
static void *holder(void *a){ (void)a; __wrap_pthread_mutex_lock(&m2); for(;;) __wrap_usleep(5000); } /* dies holding m2 */
static void *blocked(void *a){ (void)a; __wrap_usleep(20000); for(;;){ __wrap_pthread_mutex_lock(&m2); pthread_mutex_unlock(&m2);} }
int main(void){ pthread_t t;
 __wrap_pthread_create(&t,NULL,waiter,NULL); pthread_detach(t);
 __wrap_pthread_create(&t,NULL,holder,NULL); pthread_detach(t);
 __wrap_pthread_create(&t,NULL,blocked,NULL); pthread_detach(t);
 usleep(60000);
 int made=0; int left=sw2_threads_stop(2000,&made);
 printf("made %d left %d\n",made,left); return left; }
