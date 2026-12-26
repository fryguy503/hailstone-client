#include "app/character_look_model.h"

#include <cstddef>
#include <cstdint>
#include <string>

#include "game/appearance.h"
#include "game/world_state.h"
#include "net/world_packets.h"

namespace hailstone::app {

CharacterLook look_of(const net::CharacterSelectEntry& e) {
    // The same fields show_select_model puts on the model (client_app_pregame.cpp).
    CharacterLook look;
    look.race = e.shroud_race ? e.shroud_race : e.race;
    look.class_id = e.shroud_class ? e.shroud_class : e.class_;
    look.deity = e.deity;
    look.gender = e.gender;
    look.face = e.face;
    look.hair_style = e.hair_style;
    look.hair_color = e.hair_color;
    look.beard = e.beard;
    look.beard_color = e.beard_color;
    look.eye_color1 = e.eye_color1;
    look.eye_color2 = e.eye_color2;
    look.texture = e.unknown15;
    look.helm = e.unknown19;
    look.drakkin_heritage = e.drakkin_heritage;
    look.drakkin_tattoo = e.drakkin_tattoo;
    look.drakkin_details = e.drakkin_details;
    look.primary_id_file = e.primary_id_file;
    look.secondary_id_file = e.secondary_id_file;
    for (std::size_t s = 0; s < look.equip.size(); ++s) {
        look.equip[s].material = e.equip[s].material;
        look.equip[s].variation = e.equip[s].unknown1;
        look.equip[s].elite_material = e.equip[s].elite_material;
        look.equip[s].hero_forge = e.equip[s].hero_forge_model;
        look.equip[s].new_armor_type = e.equip[s].material2;
        look.equip[s].tint = e.equip[s].color;
    }
    look.equip[7].material = e.primary_id_file > 0 ? e.primary_id_file : 0;
    look.equip[8].material = e.secondary_id_file > 0 ? e.secondary_id_file : 0;
    return look;
}

void dress_model_player(game::Spawn& spawn, const CharacterLook& look, std::string_view name, int level) {
    spawn.name.assign(name);
    spawn.class_id = look.class_id;
    spawn.level = static_cast<std::uint8_t>(level);
    spawn.deity = look.deity;
    spawn.race = static_cast<std::uint16_t>(look.race);
    spawn.gender = look.gender;
    game::Appearance& a = spawn.appearance;
    a = {};
    a.face = look.face;
    a.beard = look.beard;
    a.beard_color = look.beard_color;
    a.hair_style = look.hair_style;
    a.hair_color = look.hair_color;
    a.eye_color1 = look.eye_color1;
    a.eye_color2 = look.eye_color2;
    a.texture = look.texture;
    a.helm = look.helm;
    a.drakkin_heritage = look.drakkin_heritage;
    a.drakkin_tattoo = look.drakkin_tattoo;
    a.drakkin_details = look.drakkin_details;
    a.class_id = look.class_id;
    for (std::size_t s = 0; s < look.equip.size(); ++s) {
        a.material[s] = look.equip[s].material;
        a.material_variation[s] = look.equip[s].variation;
        a.elite_material[s] = look.equip[s].elite_material;
        a.hero_forge[s] = look.equip[s].hero_forge;
        a.new_armor_type[s] = look.equip[s].new_armor_type;
        a.tint[s] = look.equip[s].tint;
    }
    a.material[7] = look.primary_id_file > 0 ? look.primary_id_file : 0;
    a.material[8] = look.secondary_id_file > 0 ? look.secondary_id_file : 0;
    game::normalize_appearance(a, look.race);
}

} // namespace hailstone::app
