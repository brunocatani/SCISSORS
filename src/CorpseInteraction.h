#pragma once
#include "Services.h"
namespace scissors::corpse_interaction {
    bool validate(Services&,const ni::SelectionQuery&,const ni::SelectionReply&);
    void classify(Services&,const ni::SelectionQuery&,ni::SelectionReply&);
    Status extract(Services&,const ni::SelectionQuery&,const ni::SelectionReply&,ni::ExtractedReference&);
}
