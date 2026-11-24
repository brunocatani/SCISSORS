// The Mods Config FO4 VR page (data/mod/ModsConfigFO4/Config/SCISSORS/spec.json)
// against SCISSORS' settings catalog: it edits SCISSORS.toml by default and
// SCISSORS_Developer.toml (omitDefault) on its Developer page, every row is an
// option of the file it edits, at its table, with SCISSORS' type and default,
// a number's slider runs over exactly the range the loader clamps to by the
// catalog's step, and every option is on the page once. Labels and help are
// not checked.
#include "Configuration.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
    namespace config=scissors::configuration;
    using nlohmann::json;

    void require(bool condition,const std::string& message) {
        if(!condition)throw std::runtime_error(message);
    }
    bool nearlyEqual(double left,double right) {
        return std::abs(left-right)<=1e-6*(std::max)({1.0,std::abs(left),std::abs(right)});
    }
    struct Row {
        const json* row;
        std::string file;
    };
    // Every row with a storage, each with its file: the nearest defaultFile above it, as Mods Config resolves it.
    void collect(const json& node,const std::string& file,std::vector<Row>& rows) {
        if(node.is_array()) {
            for(const auto& item:node)collect(item,file,rows);
            return;
        }
        if(!node.is_object())return;
        const auto own=node.contains("defaultFile")?node.at("defaultFile").get<std::string>():file;
        if(node.contains("storage"))rows.push_back({&node,own});
        for(const char* child:{"content","pages"})
            if(node.contains(child))collect(node.at(child),own,rows);
    }
    const config::NumberMetadata* numberOf(const std::string& key) {
        const auto found=std::ranges::find_if(config::kNumbers,[&](const auto& metadata){return key==metadata.key;});
        return found==config::kNumbers.end()?nullptr:&*found;
    }
}

int main() {
    try {
        std::ifstream input(SCISSORS_MODS_CONFIG_SPEC,std::ios::binary);
        require(input.good(),"cannot read the spec");
        const json spec=json::parse(std::string(std::istreambuf_iterator<char>(input),{}));
        require(spec.value("modName","")=="SCISSORS","the spec's modName is not SCISSORS");
        require(spec.at("f4sePluginRequirements")==json::array({"SCISSORS"}),"the spec does not require SCISSORS.dll");
        const auto& files=spec.at("files");
        require(files.at("config").value("root","")=="myGames"&&files.at("developer").value("root","")=="myGames"&&
            files.at("config").value("path","")=="Mods_Config/SCISSORS/SCISSORS.toml"&&
            files.at("developer").value("path","")=="Mods_Config/SCISSORS/SCISSORS_Developer.toml"&&
            spec.value("defaultFile","")=="config","the spec's files are not SCISSORS.toml (the default) and SCISSORS_Developer.toml");
        require(files.at("developer").value("omitDefault",false)&&!files.at("config").value("omitDefault",false),
            "SCISSORS_Developer.toml must have omitDefault, as it keeps only changed options, and SCISSORS.toml must not");

        std::vector<Row> rows;
        collect(spec.at("content"),"config",rows);
        collect(spec.at("pages"),"config",rows);
        const auto definitions=scissors::Configuration::definitions();
        std::set<std::string> shown;
        for(const auto& [row,file]:rows) {
            const auto& path=row->at("storage").at("path");
            require(!row->at("storage").contains("file")&&path.is_array()&&path.size()==2,
                std::format("a row's storage is not a table and key of its page's file: {}",row->at("storage").dump()));
            const auto table=path[0].get<std::string>(),key=path[1].get<std::string>(),name=table+"."+key;
            require(shown.insert(name).second,std::format("{} is on the page twice",name));
            const auto definition=std::ranges::find_if(definitions,[&](const auto& entry){return entry.table==table&&entry.key==key;});
            require(definition!=definitions.end(),std::format("{} is not a SCISSORS option",name));
            const auto group=file=="developer"?RPS::Settings::Group::Developer:RPS::Settings::Group::Player;
            require(definition->group==group,std::format("{} is shown for the other file than SCISSORS keeps it in",name));
            require(row->contains("default"),std::format("{} has no default",name));
            const auto& value=row->at("default");
            if(definition->type==RPS::Settings::ValueType::Boolean) {
                require(row->value("valueType","")=="bool"&&row->value("type","")=="switcher",std::format("{} is not a bool switcher",name));
                require(value.is_boolean()&&value.get<bool>()==(definition->defaultValue=="true"),std::format("{} has another default than SCISSORS",name));
                continue;
            }
            const auto* number=numberOf(key);
            require(number&&definition->type==RPS::Settings::ValueType::Float,std::format("{} is neither a switch nor a number",name));
            require(row->value("valueType","")=="float"&&row->value("type","")=="slider",std::format("{} is not a float slider",name));
            require(value.is_number()&&nearlyEqual(value.get<double>(),number->defaultValue),std::format("{} has another default than SCISSORS",name));
            const auto& options=row->at("valueOptions");
            require(nearlyEqual(options.at("min").get<double>(),number->minimum)&&nearlyEqual(options.at("max").get<double>(),number->maximum)&&
                nearlyEqual(options.at("step").get<double>(),number->step),
                std::format("{} slides over another range or step than SCISSORS clamps to ({} to {} by {})",name,number->minimum,number->maximum,number->step));
        }
        for(const auto& definition:definitions)
            require(shown.contains(definition.table+"."+definition.key),std::format("{}.{} is missing from the Mods Config page",definition.table,definition.key));
    }catch(const std::exception& error) {
        std::cerr<<error.what()<<'\n';
        return 1;
    }
    return 0;
}
