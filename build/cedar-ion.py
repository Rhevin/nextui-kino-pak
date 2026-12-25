# CedarC's memory (ionMemory/ionAlloc.c), made to keep a picture the player still shows: Kino hands decoded pictures to
# the GPU where they are, and the decoder may close (a seek, the end of a film) before the screen is done with them.
import sys
p = sys.argv[1]; s = open(p).read()
def sub(a, b):
    global s
    assert s.count(a) == 1, a
    s = s.replace(a, b)
sub('''    struct user_iommu_param iommu_buffer;
}buffer_node;
''', '''    struct user_iommu_param iommu_buffer;
    unsigned id;     // never given twice, as a file descriptor's number is
    int held;        // how many times kino_ion_hold() was called
    int freed;       // the decoder has let go: unmapped when the last holder does too
}buffer_node;
''')
sub('''    alloc_buffer->size    = size;
''', '''    alloc_buffer->size    = size;
    static unsigned last_id;   // under g_mutex_alloc
    alloc_buffer->id      = ++last_id;
    alloc_buffer->held    = 0;
    alloc_buffer->freed   = 0;
''')
sub('''            if (munmap((void *)(tmp->user_virt), tmp->size) < 0)
''', '''            if (tmp->held > 0)
            {
                tmp->freed = 1;
                flag = 1;
                break;
            }

            if (munmap((void *)(tmp->user_virt), tmp->size) < 0)
''')
s += '''
/* The dma-buf behind a picture, which stays until kino_ion_release(). -1: not one of ours. */
int kino_ion_hold(void *vir, unsigned *id)
{
    buffer_node *tmp;
    int fd = -1;
    pthread_mutex_lock(&g_mutex_alloc);
    if (g_alloc_context != NULL)
    {
        aw_mem_list_for_each_entry(tmp, &g_alloc_context->list, i_list)
        {
            if (tmp->vir == (unsigned long)vir && !tmp->freed)
            {
                tmp->held++;
                fd = tmp->fd_data.aw_fd;
                *id = tmp->id;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_mutex_alloc);
    return fd;
}

void kino_ion_release(void *vir)
{
    buffer_node *tmp;
    struct aw_ion_handle_data handle_data;
    pthread_mutex_lock(&g_mutex_alloc);
    if (g_alloc_context != NULL)
    {
        aw_mem_list_for_each_entry(tmp, &g_alloc_context->list, i_list)
        {
            if (tmp->vir != (unsigned long)vir)
                continue;
            if (--tmp->held == 0 && tmp->freed)
            {
                munmap((void *)(tmp->user_virt), tmp->size);
                close(tmp->fd_data.aw_fd);
                handle_data.handle = tmp->fd_data.handle;
                ioctl(g_alloc_context->fd, AW_MEM_ION_IOC_FREE, &handle_data);
                aw_mem_list_del(&tmp->i_list);
                free(tmp);
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_mutex_alloc);
}
'''
open(p, 'w').write(s)
