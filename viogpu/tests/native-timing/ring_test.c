#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
typedef uint64_t ULONGLONG;
typedef uint32_t ULONG;
typedef uint8_t BOOLEAN;
typedef uint16_t u16, __virtio16, __le16;
typedef uint32_t __virtio32, __le32;
typedef uint64_t __virtio64;
typedef void VirtIODevice;
struct virtqueue;
typedef struct { int64_t QuadPart; } PHYSICAL_ADDRESS;
struct VirtIOBufferDescriptor { PHYSICAL_ADDRESS physAddr; ULONG length; };
#define scatterlist VirtIOBufferDescriptor
#define ASSERT assert
#define KeMemoryBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define BUG_ON(x) assert(!(x))
#define DPrintf(...)
#define VQ_ADD_BUFFER_SUCCESS 0
#define DESC_INDEX(num,i) ((i)&((num)-1))
#define VIRTQ_DESC_F_NEXT 1
#define VIRTQ_DESC_F_WRITE 2
#define VIRTQ_DESC_F_INDIRECT 4
#define VRING_DESC_F_NEXT 1
#define VRING_DESC_F_WRITE 2
#define VRING_DESC_F_INDIRECT 4
#define VRING_PACKED_DESC_F_AVAIL 7
#define VRING_PACKED_DESC_F_USED 15
// PRODUCTION

int main(void)
{
    struct virtqueue_split *s=calloc(1,sizeof(*s)+8*sizeof(void *));
    s->vring.num=8; s->vring.desc=calloc(8,sizeof(*s->vring.desc));
    s->vring.avail=calloc(1,sizeof(*s->vring.avail)+8*sizeof(__virtio16));
    s->num_unused=8; s->first_unused=3; s->master_vring_avail.idx=65535;
    s->vring.desc[3].next=5; s->vring.desc[5].next=1;
    struct VirtIOBufferDescriptor sg[2]={{{123},32},{{456},24}};
    unsigned head,wrap,id; int token=5;
    virtqueue_peek_next_head_split(&s->vq,&head,&wrap,&id);
    assert(head==3 && wrap==65535 && id==3);
    assert(virtqueue_add_buf_split(&s->vq,sg,1,1,&token,NULL,0)==0);
    assert(s->vring.avail->ring[7]==head && s->vring.avail->idx==0 && s->opaque[id]==&token);
    assert(s->vring.desc[head].next==5 && s->num_unused==6);
    s->num_unused=0;
    unsigned before=s->master_vring_avail.idx;
    assert(virtqueue_add_buf_split(&s->vq,sg,1,1,&token,NULL,0)==-ENOSPC && before==s->master_vring_avail.idx);
    free(s->vring.desc);free(s->vring.avail);free(s);
    for(unsigned indirect=0;indirect<2;++indirect) {
        struct virtqueue_packed *p=calloc(1,sizeof(*p)+8*sizeof(struct vring_desc_state_packed));
        p->packed.vring.num=8;p->packed.vring.desc=calloc(8,sizeof(struct vring_packed_desc));
        p->packed.desc_state=p->desc_states;
        p->num_free=8;p->free_head=2;p->packed.next_avail_idx=7;
        p->packed.avail_wrap_counter=true;p->avail_used_flags=1<<VRING_PACKED_DESC_F_AVAIL;
        p->packed.desc_state[2].next=6;p->packed.desc_state[6].next=4;
        struct vring_packed_desc descriptors[2]={0};
        virtqueue_peek_next_head_packed(&p->vq,&head,&wrap,&id);
        assert(head==7 && wrap==0x10001 && id==2);
        assert(virtqueue_add_buf_packed(&p->vq,sg,1,1,&token,indirect?descriptors:NULL,789)==0);
        assert(p->packed.vring.desc[head].id==id && (p->packed.vring.desc[head].flags&(1<<VRING_PACKED_DESC_F_AVAIL)));
        assert(p->packed.desc_state[id].data==&token && !p->packed.avail_wrap_counter);
        virtqueue_peek_next_head_packed(&p->vq,&head,&wrap,&id);
        assert(head==(indirect?0U:1U) && wrap==0x10000 && id==(indirect?6U:4U));
        p->num_free=0;before=p->packed.next_avail_idx;
        assert(virtqueue_add_buf_packed(&p->vq,sg,1,1,&token,NULL,0)==-ENOSPC && before==p->packed.next_avail_idx);
        free(p->packed.vring.desc);free(p);
    }
}
