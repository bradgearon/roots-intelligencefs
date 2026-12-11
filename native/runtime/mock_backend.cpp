// SPDX-License-Identifier: MIT
#include <roots/model_backend.hpp>
#include <stdexcept>
namespace roots::runtime {
class mock final:public model_backend{
    std::string model;
    model_spec spec;
public:
    void load(const model_spec& m)override{spec=m;model=m.weights;}
    void unload()override{model.clear();}
    void generate(const request& r,const output& emit)override{
        if(model.empty())throw std::runtime_error("cold");
        if(r.prompt=="describe-model"){emit(spec.format);emit(":");emit(spec.loader);emit(":");emit(spec.options_json);return;}
        emit(model);emit(": ");
        if(r.messages.empty())emit(r.prompt);
        else{for(auto& m:r.messages){emit(m.role);emit("=");emit(m.content);emit(";");}emit(r.tools_json);emit(r.tool_choice_json);}
    }
};
std::unique_ptr<model_backend> make_backend(uint64_t){return std::make_unique<mock>();}
}
